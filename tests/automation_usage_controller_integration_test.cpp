#include "application/application_service_graph.h"
#include "controllers/application_controller.h"
#include "controllers/automation_controller.h"
#include "controllers/application_usage_controller.h"
#include "platform/desktop_applications_platform.h"
#include "services/application_usage_service.h"
#include "storage/repositories.h"

#include <QDate>
#include <QMutex>
#include <QMutexLocker>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QStringList>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QWaitCondition>

#include <utility>

using namespace something;

namespace {

class FixedClock final : public domain::Clock {
public:
    QDateTime nowUtc() const override { return now; }
    QTimeZone localTimeZone() const override { return QTimeZone::utc(); }

    QDateTime now;
};

class FakeUsagePlatform final : public platform::ApplicationUsagePlatform {
public:
    using ApplicationUsagePlatform::ApplicationUsagePlatform;
    bool supported() const noexcept override { return true; }
    void start() override { active = true; }
    void stop() override { active = false; }

    void publish(const QVector<platform::ApplicationUsageObservation> &items)
    {
        emit observationsReady(items, true, {});
    }

    bool active{false};
};

class FakeDesktopApplicationsPlatform final : public platform::DesktopApplicationsPlatform {
public:
    bool supported() const noexcept override { return true; }
    domain::AppError resolveExecutable(const QString &selectedPath,
                                       QString *canonicalPath) const override
    {
        {
            QMutexLocker lock(&m_mutex);
            if (m_blockNextResolve) {
                m_resolveEntered = true;
                m_resolveCondition.wakeAll();
                while (!m_releaseResolve) m_resolveCondition.wait(&m_mutex);
                m_blockNextResolve = false;
            }
        }
        if (!canonicalPath || selectedPath.isEmpty())
            return domain::AppError(domain::ErrorCategory::Validation);
        *canonicalPath = selectedPath;
        return {};
    }
    void blockNextResolve()
    {
        QMutexLocker lock(&m_mutex);
        m_blockNextResolve = true;
        m_resolveEntered = false;
        m_releaseResolve = false;
    }
    bool resolveEntered() const
    {
        QMutexLocker lock(&m_mutex);
        return m_resolveEntered;
    }
    void releaseResolve()
    {
        QMutexLocker lock(&m_mutex);
        m_releaseResolve = true;
        m_resolveCondition.wakeAll();
    }
    QImage extractExecutableIcon(const QString &canonicalPath,
        const application::CancellationToken &cancellation) const override
    {
        Q_UNUSED(canonicalPath);
        Q_UNUSED(cancellation);
        return {};
    }
    domain::AppError launchExecutable(const QString &canonicalPath,
        const application::CancellationToken &cancellation) const override
    {
        if (cancellation.isCancellationRequested()) return domain::AppError::cancelled();
        QMutexLocker lock(&m_mutex);
        if (m_blockNextLaunch) {
            m_launchEntered = true;
            m_launchCondition.wakeAll();
            while (!m_releaseLaunch) m_launchCondition.wait(&m_mutex);
            m_blockNextLaunch = false;
        }
        m_launchedPaths.push_back(canonicalPath);
        return {};
    }
    void blockNextLaunch()
    {
        QMutexLocker lock(&m_mutex);
        m_blockNextLaunch = true;
        m_launchEntered = false;
        m_releaseLaunch = false;
    }
    bool launchEntered() const
    {
        QMutexLocker lock(&m_mutex);
        return m_launchEntered;
    }
    void releaseLaunch()
    {
        QMutexLocker lock(&m_mutex);
        m_releaseLaunch = true;
        m_launchCondition.wakeAll();
    }
    QStringList launchedPaths() const
    {
        QMutexLocker lock(&m_mutex);
        return m_launchedPaths;
    }

private:
    mutable QMutex m_mutex;
    mutable QWaitCondition m_resolveCondition;
    mutable QWaitCondition m_launchCondition;
    mutable QStringList m_launchedPaths;
    mutable bool m_blockNextResolve{false};
    mutable bool m_resolveEntered{false};
    mutable bool m_releaseResolve{false};
    mutable bool m_blockNextLaunch{false};
    mutable bool m_launchEntered{false};
    mutable bool m_releaseLaunch{false};
};

domain::AutomationRule urlRule(QString id, QString trigger, QString url,
                                QString applicationId = {})
{
    domain::AutomationRule rule;
    rule.id = std::move(id);
    rule.name = QStringLiteral("Integration rule");
    rule.triggerType = std::move(trigger);
    if (rule.triggerType == QStringLiteral("schedule.time_reached")) {
        rule.triggerConfig = {{QStringLiteral("time"), QStringLiteral("09:00")},
                              {QStringLiteral("weekdays"), QVariantList{1}}};
    } else if (rule.triggerType.startsWith(QStringLiteral("application."))) {
        rule.triggerConfig = {{QStringLiteral("applicationId"), std::move(applicationId)}};
    } else {
        rule.triggerConfig = {{QStringLiteral("taskId"), 0}};
    }
    domain::AutomationAction action;
    action.type = QStringLiteral("open_url");
    action.url = std::move(url);
    rule.actions.push_back(std::move(action));
    return rule;
}

bool seedRule(application::ApplicationServiceGraph &graph,
              const domain::AutomationRule &rule)
{
    const auto operation = graph.beginOperation(QStringLiteral("seed automation integration rule"));
    if (!operation.isValid()) return false;
    QSignalSpy spy(&graph, &application::ApplicationServiceGraph::storageOperationFinished);
    if (!graph.submitStorage(operation, [rule](storage::StorageRepositories &repositories,
                                               const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto saved = repositories.automations.saveRule(rule, 0);
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        return storage::StorageReply{};
    })) {
        return false;
    }
    if (spy.count() == 0 && !spy.wait(5000)) return false;
    return !spy.last().at(2).value<domain::AppError>().isError();
}

bool waitForStorage(application::ApplicationServiceGraph &graph,
                    const std::function<storage::StorageReply(
                        storage::StorageRepositories &, const std::function<bool()> &)> &command,
                    QVariantMap *values)
{
    const auto operation = graph.beginOperation(QStringLiteral("automation integration fixture"));
    if (!operation.isValid()) return false;
    QSignalSpy finished(&graph, &application::ApplicationServiceGraph::storageOperationFinished);
    if (!graph.submitStorage(operation, command)) return false;
    if (finished.count() == 0 && !finished.wait(5000)) return false;
    if (finished.last().at(2).value<domain::AppError>().isError()) return false;
    if (values) *values = finished.last().at(1).toMap();
    return true;
}

} // namespace

class AutomationUsageControllerIntegrationTest final : public QObject {
    Q_OBJECT

private slots:
    void scheduledStartupAndMissedSlotsAreNotReplayed();
    void productionSchedulerSequencesActionsAndPersistsHistory();
    void synchronousActionOutcomeIsRecordedBeforeShutdownDrain();
    void shutdownWaitsForPendingActionHistory_data();
    void shutdownWaitsForPendingActionHistory();
    void missingLaunchTargetIsRecordedAsFailed();
    void setupPauseStopsBetweenMembersAndKeepsStartedLaunch();
    void taskCompletionWaitsForTheLatestRuleReload();
    void overdueScanFiltersDurableClaimsByRuleAndDueDate();
    void globalTaskRuleCanLaunchAFakeSavedApplication();
    void foregroundTransitionsRunOnlyOnEntry();
    void usageShutdownFlushPersistsTheActiveSession();
    void usageHistoryDeletionWaitsForBufferedCheckpoints();
    void usagePreferencesRetryAdmissionAndPersistNewestIntent();
    void shutdownRetriesAnUnsavedTrackingPause();
    void shutdownWarningAcknowledgement_data();
    void shutdownWarningAcknowledgement();
    void usageStatisticsRequestsKeepOverviewAndDetailIndependent();
};

void AutomationUsageControllerIntegrationTest::scheduledStartupAndMissedSlotsAreNotReplayed()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("schedule-skip-integration"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    QVERIFY(seedRule(graph, urlRule(QStringLiteral("schedule-rule"),
        QStringLiteral("schedule.time_reached"), QStringLiteral("https://scheduled.example/"))));

    FixedClock clock;
    clock.now = QDateTime(QDate(2026, 6, 15), QTime(9, 0, 37, 842), QTimeZone::utc());
    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&opened](const QUrl &url) { opened.push_back(url.toString()); return true; }, &clock);
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    QVERIFY(QMetaObject::invokeMethod(&controller, "checkScheduledRules", Qt::DirectConnection));
    clock.now = QDateTime(QDate(2026, 6, 15), QTime(9, 1, 15, 300), QTimeZone::utc());
    QVERIFY(QMetaObject::invokeMethod(&controller, "checkScheduledRules", Qt::DirectConnection));
    QCOMPARE(execution.count(), 0);
    QVERIFY(opened.isEmpty());

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::productionSchedulerSequencesActionsAndPersistsHistory()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("automation-integration"), temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    auto rule = urlRule(QStringLiteral("schedule-rule"),
        QStringLiteral("schedule.time_reached"), QStringLiteral("https://disabled.example/"));
    rule.actions[0].enabled = false;
    domain::AutomationAction delayedAction;
    delayedAction.type = QStringLiteral("open_url");
    delayedAction.url = QStringLiteral("https://scheduled.example/first");
    delayedAction.delayMs = 25;
    delayedAction.order = 1;
    rule.actions.push_back(delayedAction);
    domain::AutomationAction nextAction;
    nextAction.type = QStringLiteral("open_url");
    nextAction.url = QStringLiteral("https://scheduled.example/second");
    nextAction.order = 2;
    rule.actions.push_back(nextAction);
    QVERIFY(seedRule(graph, rule));

    FixedClock clock;
    clock.now = QDateTime(QDate(2026, 6, 15), QTime(8, 59, 53, 123), QTimeZone::utc());
    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&opened](const QUrl &url) { opened.push_back(url.toString()); return true; }, &clock);
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);

    QVERIFY(QMetaObject::invokeMethod(&controller, "checkScheduledRules", Qt::DirectConnection));
    clock.now = QDateTime(QDate(2026, 6, 15), QTime(9, 0, 41, 842), QTimeZone::utc());
    QVERIFY(QMetaObject::invokeMethod(&controller, "checkScheduledRules", Qt::DirectConnection));
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 2, 5000);
    QCOMPARE(opened, (QStringList{QStringLiteral("https://scheduled.example/first"),
                                  QStringLiteral("https://scheduled.example/second")}));
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("succeeded"));

    QVariantMap history;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
        const std::function<bool()> &) {
        const auto rows = repositories.automations.history(QStringLiteral("schedule-rule"),
            QStringLiteral("succeeded"), QStringLiteral("schedule.time_reached"),
            {}, {}, 10, 0);
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rows"), rows.value);
        return reply;
    }, &history));
    const QVariantList rows = history.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 1);
    const QVariantMap savedExecution = rows.constFirst().toMap();
    QCOMPARE(savedExecution.value(QStringLiteral("actionsAttempted")).toInt(), 3);
    QCOMPARE(savedExecution.value(QStringLiteral("actionsCompleted")).toInt(), 2);

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    QVERIFY(prepared.constFirst().at(0).toBool());
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::synchronousActionOutcomeIsRecordedBeforeShutdownDrain()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("automation-shutdown-action"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    auto rule = urlRule(QStringLiteral("shutdown-action-rule"),
        QStringLiteral("task.completed"), QStringLiteral("https://attempted.example/"));
    domain::AutomationAction secondAction;
    secondAction.id = QStringLiteral("second-action");
    secondAction.type = QStringLiteral("open_url");
    secondAction.url = QStringLiteral("https://must-not-run.example/");
    secondAction.order = 1;
    rule.actions.push_back(secondAction);
    QVERIFY(seedRule(graph, rule));

    controllers::AutomationController *controllerPtr = nullptr;
    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&controllerPtr, &opened](const QUrl &url) {
            opened.push_back(url.toString());
            if (controllerPtr) controllerPtr->prepareShutdown();
            return false;
        });
    controllerPtr = &controller;
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);

    controller.onTaskCompletionCommitted(QStringLiteral("task:completed:77:revision:2"),
        {{QStringLiteral("id"), 77}, {QStringLiteral("title"), QStringLiteral("Shutdown task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);

    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    QVERIFY(prepared.constFirst().at(0).toBool());
    QCOMPARE(opened, QStringList{QStringLiteral("https://attempted.example/")});
    QTRY_VERIFY_WITH_TIMEOUT(!execution.isEmpty(), 5000);
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("canceled"));

    QVariantMap history;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
        const std::function<bool()> &) {
        const auto rows = repositories.automations.history(QStringLiteral("shutdown-action-rule"),
            QStringLiteral("canceled"), QStringLiteral("task.completed"),
            {}, {}, 10, 0);
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rows"), rows.value);
        return reply;
    }, &history));
    const QVariantList rows = history.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 1);
    const QVariantMap savedExecution = rows.constFirst().toMap();
    QCOMPARE(savedExecution.value(QStringLiteral("status")).toString(), QStringLiteral("canceled"));
    QCOMPARE(savedExecution.value(QStringLiteral("actionsAttempted")).toInt(), 1);
    QCOMPARE(savedExecution.value(QStringLiteral("actionsCompleted")).toInt(), 0);
    QVERIFY(savedExecution.value(QStringLiteral("actionDetails")).toString()
        .contains(QStringLiteral("open_url: failed")));

    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::shutdownWaitsForPendingActionHistory_data()
{
    QTest::addColumn<bool>("failActionWrite");
    QTest::newRow("action-history-fails") << true;
    QTest::newRow("action-history-succeeds") << false;
}

void AutomationUsageControllerIntegrationTest::shutdownWaitsForPendingActionHistory()
{
    QFETCH(bool, failActionWrite);
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    QSemaphore storageGate;
    application::ApplicationServiceGraph graph(QStringLiteral("automation-pending-history"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    const QString firstUrl = QStringLiteral("https://attempted.example/");
    auto rule = urlRule(QStringLiteral("pending-history-rule"),
                        QStringLiteral("task.completed"), firstUrl);
    domain::AutomationAction nextAction;
    nextAction.id = QStringLiteral("next-action");
    nextAction.type = QStringLiteral("open_url");
    nextAction.url = QStringLiteral("https://must-not-run.example/");
    nextAction.order = 1;
    rule.actions.push_back(nextAction);
    QVERIFY(seedRule(graph, rule));

    const QString connectionName = QStringLiteral("automation-action-history-fixture");
    const auto removeConnection = qScopeGuard([&] { QSqlDatabase::removeDatabase(connectionName); });
    auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    database.setDatabaseName(graph.profileDirectory() + QStringLiteral("/something.sqlite"));
    QVERIFY(database.open());
    QSqlQuery fixture(database);
    if (failActionWrite) {
        QVERIFY(fixture.exec(QStringLiteral(
            "CREATE TRIGGER reject_action_history BEFORE INSERT ON automation_action_results "
            "BEGIN SELECT RAISE(ABORT,'fixture'); END")));
        fixture.finish();
    }

    QStringList opened;
    quint64 blockerId = 0;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&](const QUrl &url) {
            opened.push_back(url.toString());
            if (opened.size() == 1) {
                // Submit the blocker before the dispatcher queues the action result.
                const auto blocker = graph.beginOperation(QStringLiteral("hold action history write"));
                if (graph.submitStorage(blocker, [&storageGate](storage::StorageRepositories &,
                                                                 const std::function<bool()> &) {
                    storageGate.acquire();
                    return storage::StorageReply{};
                })) blockerId = blocker.id.value;
            }
            return true;
        });
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QCOMPARE(graph.operations().activeCount(), 0);
    auto releaseStorage = qScopeGuard([&] { storageGate.release(); });
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    QSignalSpy prepared(&controller, &controllers::AutomationController::shutdownPreparationFinished);

    controller.onTaskCompletionCommitted(QStringLiteral("task:completed:77:revision:2"),
        {{QStringLiteral("id"), 77}, {QStringLiteral("title"), QStringLiteral("Shutdown task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);

    QTRY_COMPARE_WITH_TIMEOUT(opened.size(), 1, 5000);
    QVERIFY(blockerId != 0);
    QCOMPARE(graph.operations().activeCount(), 2); // blocker and action-history write
    QCOMPARE(execution.count(), 1);
    QCOMPARE(execution.constFirst().at(1).toString(), QStringLiteral("running"));
    QSignalSpy writes(&graph, &application::ApplicationServiceGraph::storageOperationFinished);
    controller.prepareShutdown();
    controller.prepareShutdown();
    QCOMPARE(prepared.count(), 0);

    storageGate.release();
    releaseStorage.dismiss();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    QCOMPARE(prepared.constFirst().at(0).toBool(), !failActionWrite);
    QCOMPARE(prepared.constFirst().at(1).toString(), failActionWrite
        ? QStringLiteral("One or more automation action results could not be saved.") : QString());
    QCOMPARE(writes.count(), 3);
    QCOMPARE(writes.at(0).at(0).toULongLong(), blockerId);
    QCOMPARE(writes.at(1).at(2).value<domain::AppError>().category(), failActionWrite
        ? domain::ErrorCategory::Storage : domain::ErrorCategory::None);
    QCOMPARE(writes.at(2).at(2).value<domain::AppError>().category(), domain::ErrorCategory::None);
    QCOMPARE(execution.count(), 2);
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("canceled"));
    QCOMPARE(opened, QStringList{firstUrl});
    QCOMPARE(graph.operations().activeCount(), 0);

    QVERIFY(fixture.exec(QStringLiteral(
        "SELECT e.status, (SELECT COUNT(*) FROM automation_action_results a "
        "WHERE a.execution_id=e.execution_id) FROM automation_executions e "
        "WHERE e.rule_id='pending-history-rule'")));
    QVERIFY(fixture.next());
    QCOMPARE(fixture.value(0).toString(), QStringLiteral("canceled"));
    QCOMPARE(fixture.value(1).toInt(), failActionWrite ? 0 : 1);
    QVERIFY(!fixture.next());
    fixture.finish();
    database.close();

    controller.prepareShutdown();
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
    QCOMPARE(prepared.count(), 1);
    QCOMPARE(execution.count(), 2);
    QCOMPARE(opened, QStringList{firstUrl});
}

void AutomationUsageControllerIntegrationTest::missingLaunchTargetIsRecordedAsFailed()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    FakeDesktopApplicationsPlatform desktopPlatform;
    application::ApplicationServiceGraph graph(QStringLiteral("automation-missing-target"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    auto rule = urlRule(QStringLiteral("missing-target-rule"),
        QStringLiteral("task.completed"), {});
    rule.actions[0].id = QStringLiteral("missing-application-action");
    rule.actions[0].type = QStringLiteral("launch_application");
    rule.actions[0].targetId = 987654321;
    QVERIFY(seedRule(graph, rule));

    controllers::AutomationController controller(&graph, nullptr, nullptr,
        &desktopPlatform, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    controller.onTaskCompletionCommitted(QStringLiteral("missing-target-event"),
        {{QStringLiteral("id"), 78}, {QStringLiteral("title"), QStringLiteral("Missing target task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);

    QTRY_VERIFY_WITH_TIMEOUT(!execution.isEmpty()
        && execution.constLast().at(1).toString() == QStringLiteral("failed"), 5000);
    QVERIFY(desktopPlatform.launchedPaths().isEmpty());
    QVariantMap history;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
        const std::function<bool()> &) {
        const auto rows = repositories.automations.history(QStringLiteral("missing-target-rule"),
            QStringLiteral("failed"), QStringLiteral("task.completed"), {}, {}, 10, 0);
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rows"), rows.value);
        return reply;
    }, &history));
    const QVariantList rows = history.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 1);
    const QVariantMap saved = rows.constFirst().toMap();
    QCOMPARE(saved.value(QStringLiteral("actionsAttempted")).toInt(), 1);
    QCOMPARE(saved.value(QStringLiteral("actionsCompleted")).toInt(), 0);
    QVERIFY(saved.value(QStringLiteral("actionDetails")).toString()
        .contains(QStringLiteral("Target application not found.")));

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::setupPauseStopsBetweenMembersAndKeepsStartedLaunch()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    FakeDesktopApplicationsPlatform desktopPlatform;
    application::ApplicationServiceGraph graph(QStringLiteral("automation-setup-cancel"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    QVariantMap setupValues;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
        const std::function<bool()> &cancelled) {
        if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
        const auto first = repositories.applications.add(
            QStringLiteral("First Setup member"), QStringLiteral("C:/Fake/First.exe"));
        if (!first.succeeded()) return storage::StorageReply{{}, {}, first.error};
        const auto second = repositories.applications.add(
            QStringLiteral("Second Setup member"), QStringLiteral("C:/Fake/Second.exe"));
        if (!second.succeeded()) return storage::StorageReply{{}, {}, second.error};
        storage::Setup setup;
        setup.name = QStringLiteral("Two application Setup");
        setup.applicationIds = {first.value.id, second.value.id};
        const auto saved = repositories.setups.save(std::move(setup), false);
        if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("setupId"), saved.value.id);
        return reply;
    }, &setupValues));
    const qint64 setupId = setupValues.value(QStringLiteral("setupId")).toLongLong();
    QVERIFY(setupId > 0);

    auto rule = urlRule(QStringLiteral("setup-cancel-rule"),
        QStringLiteral("task.completed"), {});
    rule.actions[0].id = QStringLiteral("launch-setup-action");
    rule.actions[0].type = QStringLiteral("launch_setup");
    rule.actions[0].targetId = setupId;
    QVERIFY(seedRule(graph, rule));

    controllers::AutomationController controller(&graph, nullptr, nullptr,
        &desktopPlatform, nullptr);
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    desktopPlatform.blockNextLaunch();
    const auto releaseLaunch = qScopeGuard([&desktopPlatform] { desktopPlatform.releaseLaunch(); });
    controller.onTaskCompletionCommitted(QStringLiteral("setup-cancel-event"),
        {{QStringLiteral("id"), 79}, {QStringLiteral("title"), QStringLiteral("Setup task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);

    QTRY_VERIFY_WITH_TIMEOUT(desktopPlatform.launchEntered(), 5000);
    controller.setPaused(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.paused(), 5000);
    desktopPlatform.releaseLaunch();
    QTRY_VERIFY_WITH_TIMEOUT(!execution.isEmpty()
        && execution.constLast().at(1).toString() == QStringLiteral("canceled"), 5000);
    QCOMPARE(desktopPlatform.launchedPaths(), QStringList{QStringLiteral("C:/Fake/First.exe")});

    QVariantMap history;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
        const std::function<bool()> &) {
        const auto rows = repositories.automations.history(QStringLiteral("setup-cancel-rule"),
            QStringLiteral("canceled"), QStringLiteral("task.completed"), {}, {}, 10, 0);
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rows"), rows.value);
        return reply;
    }, &history));
    const QVariantList rows = history.value(QStringLiteral("rows")).toList();
    QCOMPARE(rows.size(), 1);
    const QVariantMap saved = rows.constFirst().toMap();
    QCOMPARE(saved.value(QStringLiteral("status")).toString(), QStringLiteral("canceled"));
    QVERIFY(saved.value(QStringLiteral("actionDetails")).toString()
        .contains(QStringLiteral("starting 1 of 2 applications")));

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::taskCompletionWaitsForTheLatestRuleReload()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("automation-reload-race"), temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    const domain::AutomationRule original = urlRule(QStringLiteral("task-rule"),
        QStringLiteral("task.completed"), QStringLiteral("https://old.example/"));
    QVERIFY(seedRule(graph, original));

    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&opened](const QUrl &url) { opened.push_back(url.toString()); return true; });
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);

    domain::AutomationRule updated = original;
    updated.actions[0].url = QStringLiteral("https://new.example/");
    QVERIFY(waitForStorage(graph,
        [updated](storage::StorageRepositories &repositories,
                  const std::function<bool()> &cancelled) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto saved = repositories.automations.saveRule(updated, 1);
            if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
            return storage::StorageReply{};
        }, nullptr));

    controller.reload();
    controller.onTaskCompletionCommitted(QStringLiteral("task:completed:41:revision:2"),
        {{QStringLiteral("id"), 41}, {QStringLiteral("title"), QStringLiteral("Integration task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);

    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 2, 5000);
    QCOMPARE(opened, QStringList{QStringLiteral("https://new.example/")});
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("succeeded"));

    QVERIFY(graph.enterProfileMaintenance());
    controller.onTaskCompletionCommitted(QStringLiteral("task:completed:41:revision:3"),
        {{QStringLiteral("id"), 41}, {QStringLiteral("title"), QStringLiteral("Integration task")},
         {QStringLiteral("priority"), QStringLiteral("medium")},
         {QStringLiteral("tags"), QStringList{}}, {QStringLiteral("dueDate"), QString()},
         {QStringLiteral("completed"), true},
         {QStringLiteral("completedAtUtc"), QStringLiteral("2026-06-15T09:00:00.000Z")}},
        false, true);
    QCOMPARE(opened.size(), 1);
    graph.leaveProfileMaintenance();
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 4, 5000);
    QCOMPARE(opened, QStringList({QStringLiteral("https://new.example/"),
                                  QStringLiteral("https://new.example/")}));
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("succeeded"));

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::overdueScanFiltersDurableClaimsByRuleAndDueDate()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("overdue-scan"), temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    const QDate today = QDate::currentDate();
    const QString originalDueDate = today.addDays(-2).toString(Qt::ISODate);
    const QString changedDueDate = today.addDays(-3).toString(Qt::ISODate);
    QVariantMap fixture;
    QVERIFY(waitForStorage(graph, [originalDueDate](storage::StorageRepositories &repositories,
       const std::function<bool()> &cancelled) {
        storage::TaskInput input;
        input.title = QStringLiteral("Task without the required tag");
        input.dueDate = originalDueDate;
        input.priority = QStringLiteral("high");
        for (int i = 0; i < storage::TaskRepository::OverdueAutomationBatchSize; ++i) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto task = repositories.tasks.create(input);
            if (!task.succeeded()) return storage::StorageReply{{}, {}, task.error};
        }
        input.title = QStringLiteral("Task with the wrong priority");
        input.priority = QStringLiteral("low");
        input.tags = QStringList{QStringLiteral("Other"), QStringLiteral("Work")};
        const auto lowPriorityTask = repositories.tasks.create(input);
        if (!lowPriorityTask.succeeded()) return storage::StorageReply{{}, {}, lowPriorityTask.error};
        input.title = QStringLiteral("Matching task on the second page");
        input.priority = QStringLiteral("high");
        const auto target = repositories.tasks.create(input);
        if (!target.succeeded()) return storage::StorageReply{{}, {}, target.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("taskId"), target.value.id);
        return reply;
    }, &fixture));
    const qint64 taskId = fixture.value(QStringLiteral("taskId")).toLongLong();
    QVERIFY(taskId > 0);

    const QString firstUrl = QStringLiteral("https://first.example/");
    const QString secondUrl = QStringLiteral("https://second.example/");
    auto firstRule = urlRule(QStringLiteral("overdue-first"), QStringLiteral("task.overdue"), firstUrl);
    firstRule.triggerConfig.insert(QStringLiteral("priority"), QStringLiteral("high"));
    firstRule.conditions = {{QStringLiteral("task_tag"), QStringLiteral("work"), {}}};
    QVERIFY(seedRule(graph, firstRule));

    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, nullptr, nullptr, nullptr,
        nullptr, [&opened](const QUrl &url) { opened.push_back(url.toString()); return true; });
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    const auto tick = [&] {
        return QMetaObject::invokeMethod(&controller, "checkOverdueTasks", Qt::DirectConnection);
    };
    QVERIFY(tick());
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 2, 5000);
    QCOMPARE(opened, QStringList{firstUrl});

    QVariantMap pruned;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
       const std::function<bool()> &) {
        const auto removed = repositories.automations.pruneHistory(
            QDateTime::currentDateTimeUtc().addSecs(1).toString(Qt::ISODateWithMs));
        if (!removed.succeeded()) return storage::StorageReply{{}, {}, removed.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("removed"), removed.value);
        return reply;
    }, &pruned));
    QCOMPARE(pruned.value(QStringLiteral("removed")).toInt(), 1);
    {
        QSignalSpy storageReplies(&graph, &application::ApplicationServiceGraph::storageOperationFinished);
        QVERIFY(tick());
        QTRY_COMPARE_WITH_TIMEOUT(graph.operations().activeCount(), 0, 5000);
        QCOMPARE(storageReplies.count(), 1);
        QCOMPARE(execution.count(), 2);
        QCOMPARE(opened, QStringList{firstUrl});
    }

    auto secondRule = firstRule;
    secondRule.id = QStringLiteral("overdue-second");
    secondRule.actions[0].url = secondUrl;
    QVERIFY(seedRule(graph, secondRule));
    controller.reload();
    QTRY_COMPARE_WITH_TIMEOUT(controller.rules().size(), 2, 5000);
    QVERIFY(tick());
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 4, 5000);
    QCOMPARE(opened, QStringList({firstUrl, secondUrl}));

    QVERIFY(waitForStorage(graph, [taskId, changedDueDate](storage::StorageRepositories &repositories,
       const std::function<bool()> &) {
        const auto existing = repositories.tasks.get(taskId);
        if (!existing.succeeded()) return storage::StorageReply{{}, {}, existing.error};
        storage::TaskInput input;
        input.title = existing.value.title;
        input.priority = existing.value.priority;
        input.dueDate = changedDueDate;
        const auto saved = repositories.tasks.update(taskId, existing.value.revision, input);
        return storage::StorageReply{{}, {}, saved.error};
    }, nullptr));
    QVERIFY(tick());
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 8, 5000);
    QCOMPARE(opened.count(firstUrl), 2);
    QCOMPARE(opened.count(secondUrl), 2);

    QVariantMap history;
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
       const std::function<bool()> &) {
        const auto rows = repositories.automations.history({}, QStringLiteral("succeeded"),
            QStringLiteral("task.overdue"), {}, {}, 10, 0);
        if (!rows.succeeded()) return storage::StorageReply{{}, {}, rows.error};
        storage::StorageReply reply;
        reply.values.insert(QStringLiteral("rows"), rows.value);
        return reply;
    }, &history));
    QStringList eventIds;
    for (const auto &row : history.value(QStringLiteral("rows")).toList())
        eventIds.push_back(row.toMap().value(QStringLiteral("eventId")).toString());
    const QString originalEvent = QStringLiteral("task:overdue:%1:%2").arg(taskId).arg(originalDueDate);
    const QString changedEvent = QStringLiteral("task:overdue:%1:%2").arg(taskId).arg(changedDueDate);
    QCOMPARE(eventIds.size(), 3);
    QCOMPARE(eventIds.count(originalEvent), 1);
    QCOMPARE(eventIds.count(changedEvent), 2);

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::globalTaskRuleCanLaunchAFakeSavedApplication()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    FakeDesktopApplicationsPlatform desktopPlatform;
    application::ApplicationServiceGraph graph(QStringLiteral("global-task-rule-integration"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    QVariantMap applicationValues;
    QVERIFY(waitForStorage(graph,
        [](storage::StorageRepositories &repositories,
           const std::function<bool()> &cancelled) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            const auto saved = repositories.applications.add(
                QStringLiteral("Discord test target"), QStringLiteral("C:/Fake/Discord.exe"));
            if (!saved.succeeded()) return storage::StorageReply{{}, {}, saved.error};
            storage::StorageReply reply;
            reply.values.insert(QStringLiteral("applicationId"), saved.value.id);
            return reply;
        }, &applicationValues));
    const qint64 applicationId = applicationValues.value(QStringLiteral("applicationId")).toLongLong();
    QVERIFY(applicationId > 0);

    controllers::AutomationController controller(&graph, nullptr, nullptr, &desktopPlatform, nullptr);
    const auto releaseResolver = qScopeGuard([&desktopPlatform] { desktopPlatform.releaseResolve(); });
    QTRY_VERIFY_WITH_TIMEOUT(controller.ready(), 5000);
    QSignalSpy saved(&controller, &controllers::AutomationController::ruleSaved);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    QVariantMap rule{
        {QStringLiteral("name"), QStringLiteral("Finish work -> Open Discord")},
        {QStringLiteral("description"), QStringLiteral("Open Discord after the selected task is completed.")},
        {QStringLiteral("triggerType"), QStringLiteral("task.completed")},
        {QStringLiteral("triggerConfig"), QVariantMap{{QStringLiteral("taskId"), 41}}},
        {QStringLiteral("conditions"), QVariantList{}},
        {QStringLiteral("actions"), QVariantList{QVariantMap{
            {QStringLiteral("type"), QStringLiteral("launch_application")},
            {QStringLiteral("targetId"), applicationId},
            {QStringLiteral("delayMs"), 0},
            {QStringLiteral("enabled"), true},
            {QStringLiteral("order"), 0}}}}
    };
    controller.saveRule(rule);
    QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 1, 5000);
    QCOMPARE(controller.rules().size(), 1);
    QVariantMap savedRule = controller.rules().constFirst().toMap();
    const QString ruleId = savedRule.value(QStringLiteral("id")).toString();
    QVERIFY(!ruleId.isEmpty());
    QCOMPARE(savedRule.value(QStringLiteral("name")).toString(),
             QStringLiteral("Finish work -> Open Discord"));

    savedRule.insert(QStringLiteral("description"),
                     QStringLiteral("Updated from the rule editor."));
    controller.saveRule(savedRule, savedRule.value(QStringLiteral("revision")).toLongLong());
    QTRY_COMPARE_WITH_TIMEOUT(saved.count(), 2, 5000);
    controller.setRuleEnabled(ruleId, false);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.rules().constFirst().toMap()
                                  .value(QStringLiteral("enabled")).toBool(), 5000);

    const QVariantMap task{
        {QStringLiteral("id"), 41},
        {QStringLiteral("title"), QStringLiteral("Finish work")},
        {QStringLiteral("priority"), QStringLiteral("medium")},
        {QStringLiteral("tags"), QStringList{}},
        {QStringLiteral("dueDate"), QString()},
        {QStringLiteral("completed"), true},
        {QStringLiteral("completedAtUtc"), QStringLiteral("2026-11-01T09:00:00.000Z")}
    };
    controller.onTaskCompletionCommitted(QStringLiteral("41:revision:2"), task, false, true);
    QTest::qWait(25);
    QVERIFY(desktopPlatform.launchedPaths().isEmpty());

    controller.setRuleEnabled(ruleId, true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.rules().constFirst().toMap()
                                  .value(QStringLiteral("enabled")).toBool(), 5000);
    desktopPlatform.blockNextResolve();
    controller.onTaskCompletionCommitted(QStringLiteral("41:revision:3"), task, false, true);
    QTRY_VERIFY_WITH_TIMEOUT(desktopPlatform.resolveEntered(), 5000);
    controller.setPaused(true);
    QTRY_VERIFY_WITH_TIMEOUT(controller.paused(), 5000);
    desktopPlatform.releaseResolve();
    QTRY_VERIFY_WITH_TIMEOUT(!execution.isEmpty()
        && execution.constLast().at(1).toString() == QStringLiteral("canceled"), 5000);
    QVERIFY(desktopPlatform.launchedPaths().isEmpty());

    controller.setPaused(false);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.paused(), 5000);
    desktopPlatform.blockNextResolve();
    controller.onTaskCompletionCommitted(QStringLiteral("41:revision:4"), task, false, true);
    QTRY_VERIFY_WITH_TIMEOUT(desktopPlatform.resolveEntered(), 5000);
    const qsizetype previousOutcomes = execution.size();
    const auto revisionBeforeReload = controller.rules().constFirst().toMap()
        .value(QStringLiteral("revision")).toLongLong();
    QVERIFY(waitForStorage(graph, [](storage::StorageRepositories &repositories,
                                    const std::function<bool()> &) {
        const auto rules = repositories.automations.rules();
        if (!rules.succeeded() || rules.value.size() != 1)
            return storage::StorageReply{{}, {}, domain::AppError(domain::ErrorCategory::Storage)};
        auto updatedRule = rules.value.constFirst();
        updatedRule.description = QStringLiteral("Changed through storage before rule reload.");
        const auto saved = repositories.automations.saveRule(updatedRule, updatedRule.revision);
        return storage::StorageReply{{}, {}, saved.error};
    }, nullptr));
    controller.reload();
    QTRY_COMPARE_WITH_TIMEOUT(controller.rules().constFirst().toMap()
        .value(QStringLiteral("revision")).toLongLong(), revisionBeforeReload + 1, 5000);
    desktopPlatform.releaseResolve();
    QTRY_VERIFY_WITH_TIMEOUT(execution.size() > previousOutcomes
        && execution.constLast().at(1).toString() == QStringLiteral("canceled"), 5000);
    QVERIFY(desktopPlatform.launchedPaths().isEmpty());

    controller.onTaskCompletionCommitted(QStringLiteral("41:revision:5"), task, false, true);
    QTRY_VERIFY_WITH_TIMEOUT(!execution.isEmpty()
        && execution.constLast().at(1).toString() == QStringLiteral("succeeded"), 5000);
    QCOMPARE(desktopPlatform.launchedPaths(), QStringList{QStringLiteral("C:/Fake/Discord.exe")});

    controller.loadHistory();
    QTRY_VERIFY_WITH_TIMEOUT(!controller.history().isEmpty(), 5000);
    QCOMPARE(controller.history().constFirst().toMap().value(QStringLiteral("status")).toString(),
             QStringLiteral("succeeded"));

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    controller.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::usageShutdownFlushPersistsTheActiveSession()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("usage-shutdown-integration"), temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive() && platform.active, 5000);
    const QString applicationId = QStringLiteral("path:c:/apps/integration.exe");
    platform.publish({{applicationId, QStringLiteral("C:/Apps/integration.exe"),
        QStringLiteral("integration.exe"), QStringLiteral("Integration App"),
        QStringLiteral("process-1"), QStringLiteral("ForegroundWindowed")}});
    QCOMPARE(usage.liveApplications().size(), 1);
    QTest::qWait(75);

    QVERIFY(graph.enterProfileMaintenance());
    usage.setTrackingEnabled(false);
    QVERIFY(usage.trackingEnabled());
    QVERIFY(!usage.trackingActive());
    QVERIFY(!platform.active);
    graph.leaveProfileMaintenance();
    QTRY_VERIFY_WITH_TIMEOUT(usage.trackingActive() && platform.active, 5000);
    platform.publish({{applicationId, QStringLiteral("C:/Apps/integration.exe"),
        QStringLiteral("integration.exe"), QStringLiteral("Integration App"),
        QStringLiteral("process-2"), QStringLiteral("ForegroundWindowed")}});
    QCOMPARE(usage.liveApplications().size(), 1);
    QTest::qWait(75);

    QSignalSpy flushed(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 5000);
    QVERIFY(flushed.constFirst().at(0).toBool());

    QVariantMap values;
    QVERIFY(waitForStorage(graph,
        [applicationId](storage::StorageRepositories &repositories,
                        const std::function<bool()> &cancelled) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            QString diagnostic;
            const QVariantMap detail = repositories.applicationUsage.queryApplication(
                applicationId, QStringLiteral("0001-01-01"), QStringLiteral("9999-12-31"),
                {}, {}, &diagnostic);
            if (!diagnostic.isEmpty())
                return storage::StorageReply{{}, {}, domain::AppError(domain::ErrorCategory::Storage)};
            storage::StorageReply reply;
            reply.values.insert(QStringLiteral("detail"), detail);
            return reply;
        }, &values));
    const QVariantMap detail = values.value(QStringLiteral("detail")).toMap();
    QCOMPARE(detail.value(QStringLiteral("applicationId")).toString(), applicationId);
    QVERIFY(!detail.value(QStringLiteral("running")).toBool());
    QCOMPARE(detail.value(QStringLiteral("sessionCount")).toInt(), 2);
    QVERIFY(detail.value(QStringLiteral("totalMs")).toLongLong() > 0);

    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::usageHistoryDeletionWaitsForBufferedCheckpoints()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("usage-delete-order"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive(), 5000);
    const QString applicationId = QStringLiteral("path:c:/apps/delete-order.exe");
    const auto publish = [&platform, &applicationId](const QString &processId) {
        platform.publish({{applicationId, QStringLiteral("C:/Apps/delete-order.exe"),
            QStringLiteral("delete-order.exe"), QStringLiteral("Delete Order"),
            processId, QStringLiteral("ForegroundWindowed")}});
    };
    publish(QStringLiteral("process-before-delete"));
    QTRY_COMPARE_WITH_TIMEOUT(usage.liveApplications().size(), 1, 5000);
    QTest::qWait(40);

    QMutex mutex;
    QWaitCondition condition;
    bool entered = false;
    bool release = false;
    const auto blocker = graph.beginOperation(QStringLiteral("hold usage deletion ordering"));
    QVERIFY(blocker.isValid());
    QVERIFY(graph.submitStorage(blocker,
        [&mutex, &condition, &entered, &release](storage::StorageRepositories &,
                                                const std::function<bool()> &) {
            QMutexLocker lock(&mutex);
            entered = true;
            condition.wakeAll();
            while (!release) condition.wait(&mutex);
            return storage::StorageReply{};
        }));
    {
        QMutexLocker lock(&mutex);
        if (!entered) QVERIFY(condition.wait(&mutex, 5000));
        QVERIFY(entered);
    }
    usage.deleteHistory(applicationId);
    QVERIFY(usage.liveApplications().isEmpty());
    {
        QMutexLocker lock(&mutex);
        release = true;
        condition.wakeAll();
    }

    const auto historyForApplication = [&graph, &applicationId](QVariantMap *detail) {
        return waitForStorage(graph,
            [&applicationId](storage::StorageRepositories &repositories,
                             const std::function<bool()> &cancelled) {
                if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
                QString diagnostic;
                const QVariantMap result = repositories.applicationUsage.queryApplication(
                    applicationId, QStringLiteral("0001-01-01"), QStringLiteral("9999-12-31"),
                    {}, {}, &diagnostic);
                if (!diagnostic.isEmpty())
                    return storage::StorageReply{{}, {}, domain::AppError(domain::ErrorCategory::Storage)};
                storage::StorageReply reply;
                reply.values.insert(QStringLiteral("detail"), result);
                return reply;
            }, detail);
    };
    QVariantMap detail;
    QTRY_VERIFY_WITH_TIMEOUT(historyForApplication(&detail)
        && detail.value(QStringLiteral("sessionCount")).toInt() == 0, 8000);

    QVERIFY(usage.trackingEnabled() && usage.trackingActive());
    publish(QStringLiteral("process-after-delete"));
    QTRY_COMPARE_WITH_TIMEOUT(usage.liveApplications().size(), 1, 5000);
    QTest::qWait(40);
    QSignalSpy flushed(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 5000);
    QVERIFY(flushed.constFirst().at(0).toBool());
    QVERIFY(historyForApplication(&detail));
    QCOMPARE(detail.value(QStringLiteral("sessionCount")).toInt(), 1);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::usagePreferencesRetryAdmissionAndPersistNewestIntent()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("usage-preference-retry"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive(), 5000);

    QMutex mutex;
    QWaitCondition condition;
    bool entered = false;
    bool release = false;
    const auto blockingOperation = graph.beginOperation(QStringLiteral("fill usage preference queue"));
    QVERIFY(blockingOperation.isValid());
    QVERIFY(graph.submitStorage(blockingOperation,
        [&mutex, &condition, &entered, &release](storage::StorageRepositories &,
                                                const std::function<bool()> &) {
            QMutexLocker lock(&mutex);
            entered = true;
            condition.wakeAll();
            while (!release) condition.wait(&mutex);
            return storage::StorageReply{};
        }));
    {
        QMutexLocker lock(&mutex);
        if (!entered) QVERIFY(condition.wait(&mutex, 5000));
        QVERIFY(entered);
    }

    for (int index = 1; index < storage::StorageWorker::maximumPendingOperations(); ++index) {
        const auto operation = graph.beginOperation(QStringLiteral("fill storage queue"));
        QVERIFY(operation.isValid());
        QVERIFY(graph.submitStorage(operation,
            [](storage::StorageRepositories &, const std::function<bool()> &) {
                return storage::StorageReply{};
            }));
    }
    usage.setTrackingEnabled(false);
    QVERIFY(!usage.trackingEnabled());
    QVERIFY(!usage.trackingActive());
    QVERIFY(usage.trackingStatus().contains(QStringLiteral("not yet confirmed")));
    {
        QMutexLocker lock(&mutex);
        release = true;
        condition.wakeAll();
    }
    QTRY_VERIFY_WITH_TIMEOUT(usage.trackingStatus() == QStringLiteral("Tracking is paused."), 8000);

    const auto storeEnabled = [&graph](bool expected) {
        QVariantMap values;
        const bool queried = waitForStorage(graph,
            [expected](storage::StorageRepositories &repositories,
                       const std::function<bool()> &cancelled) {
                if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
                bool enabled = true;
                int retention = 0;
                QVector<storage::ApplicationUsageExclusion> exclusions;
                QString diagnostic;
                if (!repositories.applicationUsage.loadConfiguration(
                        &enabled, &retention, &exclusions, &diagnostic))
                    return storage::StorageReply{{}, {}, domain::AppError(domain::ErrorCategory::Storage)};
                storage::StorageReply reply;
                reply.values.insert(QStringLiteral("enabled"), enabled);
                return reply;
            }, &values);
        return queried && values.value(QStringLiteral("enabled")).toBool() == expected;
    };
    QVERIFY(storeEnabled(false));

    usage.setTrackingEnabled(true);
    QTRY_VERIFY_WITH_TIMEOUT(storeEnabled(true), 5000);
    QVERIFY(usage.trackingEnabled());
    usage.setTrackingEnabled(false);
    QTRY_VERIFY_WITH_TIMEOUT(usage.trackingStatus() == QStringLiteral("Tracking is paused."), 5000);
    QVERIFY(storeEnabled(false));

    QSignalSpy firstFlush(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(firstFlush.count(), 1, 5000);
    QVERIFY(firstFlush.constFirst().at(0).toBool());

    FakeUsagePlatform restartedPlatform;
    services::ApplicationUsageService restarted(&graph, &restartedPlatform);
    QTRY_VERIFY_WITH_TIMEOUT(restarted.ready(), 5000);
    QVERIFY(!restarted.trackingEnabled());
    QVERIFY(!restartedPlatform.active);
    QSignalSpy restartedFlush(&restarted,
        &services::ApplicationUsageService::shutdownFlushFinished);
    restarted.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(restartedFlush.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::shutdownRetriesAnUnsavedTrackingPause()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("usage-shutdown-preference"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive(), 5000);

    const QString connectionName = QStringLiteral("usage-shutdown-preference-fixture");
    const auto removeConnection = qScopeGuard([&] { QSqlDatabase::removeDatabase(connectionName); });
    auto database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    database.setDatabaseName(graph.profileDirectory() + QStringLiteral("/something.sqlite"));
    QVERIFY(database.open());
    QSqlQuery fixture(database);
    QVERIFY(fixture.exec(QStringLiteral(
        "CREATE TRIGGER reject_pause BEFORE INSERT ON usage_tracking_settings "
        "WHEN NEW.key='enabled' AND NEW.value='0' BEGIN SELECT RAISE(ABORT,'fixture'); END")));
    fixture.finish();

    QSignalSpy finished(&graph, &application::ApplicationServiceGraph::storageOperationFinished);
    usage.setTrackingEnabled(false);
    QVERIFY(!usage.trackingActive());
    if (finished.isEmpty()) QVERIFY(finished.wait(5000));
    QCOMPARE(finished.constLast().at(2).value<domain::AppError>().category(),
             domain::ErrorCategory::Storage);
    QVERIFY(usage.trackingStatus().contains(QStringLiteral("not yet confirmed")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TRIGGER reject_pause")));
    fixture.finish();

    // Shutdown runs before the preference retry timer gets another turn.
    QSignalSpy flushed(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 5000);
    QVERIFY(flushed.constFirst().at(0).toBool());
    QVERIFY(fixture.exec(QStringLiteral(
        "SELECT value FROM usage_tracking_settings WHERE key='enabled'")));
    QVERIFY(fixture.next());
    QCOMPARE(fixture.value(0).toString(), QStringLiteral("0"));
    fixture.finish();
    database.close();
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::shutdownWarningAcknowledgement_data()
{
    QTest::addColumn<bool>("saveSucceeded");
    QTest::addColumn<bool>("systemShutdown");
    QTest::newRow("ordinary-success") << true << false;
    QTest::newRow("interactive-failure") << false << false;
    QTest::newRow("system-shutdown-failure") << false << true;
}

void AutomationUsageControllerIntegrationTest::shutdownWarningAcknowledgement()
{
    QFETCH(bool, saveSucceeded);
    QFETCH(bool, systemShutdown);
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("shutdown-warning"), temporary.path());
    controllers::ApplicationController controller(&graph);
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    QSignalSpy warning(&controller, &controllers::ApplicationController::shutdownWarningRequested);
    QSignalSpy finished(&controller, &controllers::ApplicationController::shutdownFinished);
    if (systemShutdown) controller.beginSystemShutdown();
    controller.requestShutdown();
    controller.reportShutdownPreparationResult(true, {});
    const QString diagnostic = QStringLiteral("The usage tracking pause could not be saved.");
    controller.reportShutdownPreparationResult(saveSucceeded, diagnostic);
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
    if (saveSucceeded || systemShutdown) {
        QCOMPARE(warning.count(), 0);
        QCOMPARE(finished.count(), 1);
        return;
    }

    QCOMPARE(warning.count(), 1);
    QCOMPARE(finished.count(), 0);
    QCOMPARE(controller.shutdownErrorMessage(), diagnostic);
    controller.acknowledgeShutdownWarning();
    controller.acknowledgeShutdownWarning();
    QCOMPARE(finished.count(), 1);
}

void AutomationUsageControllerIntegrationTest::usageStatisticsRequestsKeepOverviewAndDetailIndependent()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("usage-statistics-race"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);

    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive(), 5000);
    const QString localDay = QDate::currentDate().toString(Qt::ISODate);
    const QString backgroundId = QStringLiteral("path:c:/apps/background-only.exe");
    const QString foregroundId = QStringLiteral("path:c:/apps/foreground.exe");
    storage::ApplicationUsageCheckpoint batch;
    batch.applications.push_back({backgroundId, QStringLiteral("C:/Apps/background-only.exe"),
        QStringLiteral("background-only.exe"), QStringLiteral("Eight minute app"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:08:00.000Z")});
    batch.sessions.push_back({QStringLiteral("background-session"), backgroundId,
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:08:00.000Z"),
        QStringLiteral("2026-11-01T08:08:00.000Z"), QStringLiteral("closed"), 480000, false});
    batch.segments.push_back({QStringLiteral("background-segment"),
        QStringLiteral("background-session"), backgroundId, QStringLiteral("BackgroundVisible"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:08:00.000Z"),
        localDay, 11, 480000});
    batch.applications.push_back({foregroundId, QStringLiteral("C:/Apps/foreground.exe"),
        QStringLiteral("foreground.exe"), QStringLiteral("Foreground app"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:02:00.000Z")});
    batch.sessions.push_back({QStringLiteral("foreground-session"), foregroundId,
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:02:00.000Z"),
        QStringLiteral("2026-11-01T08:02:00.000Z"), QStringLiteral("closed"), 120000, false});
    batch.segments.push_back({QStringLiteral("foreground-segment"),
        QStringLiteral("foreground-session"), foregroundId, QStringLiteral("ForegroundFullscreen"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:02:00.000Z"),
        localDay, 11, 120000});
    QVERIFY(waitForStorage(graph,
        [batch](storage::StorageRepositories &repositories,
                const std::function<bool()> &cancelled) {
            if (cancelled()) return storage::StorageReply{{}, {}, domain::AppError::cancelled()};
            if (!repositories.applicationUsage.recordCheckpoint(batch, 0))
                return storage::StorageReply{{}, {}, domain::AppError(domain::ErrorCategory::Storage)};
            return storage::StorageReply{};
        }, nullptr));

    controllers::ApplicationUsageController controller(&graph, &usage);
    controller.setPageVisible(true);
    controller.loadApplicationChoices();
    controller.selectApplication(backgroundId);
    controller.selectApplication(foregroundId);
    QTRY_VERIFY_WITH_TIMEOUT(!controller.loading(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(graph.operations().activeCount(), 0, 5000);

    QCOMPARE(controller.applicationChoices().size(), 2);
    QCOMPARE(controller.overview().value(QStringLiteral("totalMs")).toLongLong(), 600000);
    QCOMPARE(controller.overview().value(QStringLiteral("foregroundMs")).toLongLong(), 120000);
    QCOMPARE(controller.overview().value(QStringLiteral("applicationCount")).toLongLong(), 2);
    QCOMPARE(controller.overview().value(QStringLiteral("mostUsed")).toMap()
                 .value(QStringLiteral("name")).toString(), QStringLiteral("Eight minute app"));
    QCOMPARE(controller.detail().value(QStringLiteral("applicationId")).toString(), foregroundId);
    QCOMPARE(controller.detail().value(QStringLiteral("totalMs")).toLongLong(), 120000);

    controller.selectApplication(backgroundId);
    controller.clearSelection();
    QTRY_COMPARE_WITH_TIMEOUT(graph.operations().activeCount(), 0, 5000);
    QVERIFY(controller.detail().isEmpty());
    QCOMPARE(controller.overview().value(QStringLiteral("totalMs")).toLongLong(), 600000);

    controller.selectApplication(backgroundId);
    controller.refresh();
    QTRY_VERIFY_WITH_TIMEOUT(!controller.loading(), 5000);
    QTRY_COMPARE_WITH_TIMEOUT(graph.operations().activeCount(), 0, 5000);
    QCOMPARE(controller.detail().value(QStringLiteral("totalMs")).toLongLong(), 480000);
    QCOMPARE(controller.overview().value(QStringLiteral("totalMs")).toLongLong(), 600000);

    QSignalSpy flushed(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

void AutomationUsageControllerIntegrationTest::foregroundTransitionsRunOnlyOnEntry()
{
    QTemporaryDir temporary;
    QVERIFY(temporary.isValid());
    application::ApplicationServiceGraph graph(QStringLiteral("foreground-entry-integration"),
                                               temporary.path());
    graph.start();
    QTRY_VERIFY_WITH_TIMEOUT(
        graph.lifecycle().state() == application::ApplicationLifecycle::State::Running, 5000);
    const QString applicationId = QStringLiteral("path:c:/apps/integration.exe");
    QVERIFY(seedRule(graph, urlRule(QStringLiteral("foreground-rule"),
        QStringLiteral("application.foreground_entered"), QStringLiteral("https://foreground.example/"),
        applicationId)));

    FakeUsagePlatform platform;
    services::ApplicationUsageService usage(&graph, &platform);
    QStringList opened;
    controllers::AutomationController controller(&graph, nullptr, &usage, nullptr, nullptr,
        nullptr, [&opened](const QUrl &url) { opened.push_back(url.toString()); return true; });
    QTRY_VERIFY_WITH_TIMEOUT(usage.ready() && usage.trackingActive() && controller.ready(), 5000);
    QSignalSpy execution(&controller, &controllers::AutomationController::executionChanged);
    const auto publishState = [&platform, &applicationId](const QString &state) {
        platform.publish({{applicationId, QStringLiteral("C:/Apps/integration.exe"),
            QStringLiteral("integration.exe"), QStringLiteral("Integration App"),
            QStringLiteral("process-1"), state}});
    };

    publishState(QStringLiteral("ForegroundWindowed"));
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 2, 5000);
    QTest::qWait(10);
    publishState(QStringLiteral("ForegroundFullscreen"));
    QCOMPARE(execution.count(), 2);
    QTest::qWait(10);
    publishState(QStringLiteral("Minimized"));
    QTest::qWait(5100); // Let the production foreground cooldown expire.
    publishState(QStringLiteral("ForegroundWindowed"));
    QTRY_COMPARE_WITH_TIMEOUT(execution.count(), 4, 5000);
    QCOMPARE(opened, QStringList({QStringLiteral("https://foreground.example/"),
                                  QStringLiteral("https://foreground.example/")}));
    QCOMPARE(execution.constLast().at(1).toString(), QStringLiteral("succeeded"));

    QSignalSpy prepared(&controller,
        &controllers::AutomationController::shutdownPreparationFinished);
    QSignalSpy flushed(&usage, &services::ApplicationUsageService::shutdownFlushFinished);
    controller.prepareShutdown();
    usage.prepareShutdown();
    QTRY_COMPARE_WITH_TIMEOUT(prepared.count(), 1, 5000);
    QTRY_COMPARE_WITH_TIMEOUT(flushed.count(), 1, 5000);
    graph.shutdown();
    QTRY_VERIFY_WITH_TIMEOUT(graph.isShutdownComplete(), 5000);
}

QTEST_GUILESS_MAIN(AutomationUsageControllerIntegrationTest)
#include "automation_usage_controller_integration_test.moc"
