#include <QtTest>

#include "domain/application_usage_time.h"
#include "storage/application_usage_repository.h"
#include "storage/repositories.h"
#include "storage/schema_migrator.h"

#include <QDate>
#include <QDateTime>
#include <QSqlQuery>
#include <QTime>
#include <QUuid>

using namespace something;

class ApplicationUsageFeatureTest final : public QObject {
    Q_OBJECT

private slots:
    void usageIntervalsPreserveHourBoundariesAndClockDiscontinuities();
    void migrationCreatesUsageSchemaWithoutReplacingExistingData();
    void checkpointsAggregateAllFourStatesAndUnknownTime();
    void eightMinutesOfBackgroundUsageAppearInOverview();
    void overviewTotalsIncludeApplicationsBeyondVisiblePage();
    void exclusionsConfigurationRecoveryAndHistoryDeletion();
    void staleCheckpointCannotReopenOrRegressClosedSession();
    void failedPreferenceWriteLeavesDurableValueAndDataUntouched();
};

void ApplicationUsageFeatureTest::usageIntervalsPreserveHourBoundariesAndClockDiscontinuities()
{
    const QTimeZone utc = QTimeZone::utc();
    const QDateTime start(QDate(2026, 11, 29), QTime(23, 59, 59), utc);
    const QDateTime end = start.addMSecs(3000);
    const auto buckets = domain::bucketUsageTime(3001, start, end, utc);
    QCOMPARE(buckets.size(), 2);
    QCOMPARE(buckets.at(0).localDay, QDate(2026, 11, 29));
    QCOMPARE(buckets.at(0).localHour, 23);
    QCOMPARE(buckets.at(0).durationMs, qint64(1000));
    QCOMPARE(buckets.at(1).startUtc, buckets.at(0).endUtc);
    QCOMPARE(buckets.at(1).localDay, QDate(2026, 11, 30));
    QCOMPARE(buckets.at(1).localHour, 0);
    QCOMPARE(buckets.at(1).durationMs, qint64(2001));

    const auto estimated = domain::bucketUsageTime(3000, start, start, utc);
    QCOMPARE(estimated.size(), 1);
    QVERIFY(estimated.first().estimated);
    QCOMPARE(estimated.first().startUtc, start.addMSecs(-3000));
    QCOMPARE(estimated.first().localHour, 23);

    const auto active = QStringLiteral("ForegroundWindowed");
    const auto clockChange = domain::assessUsageInterval(3000, active, 3000, 0, 3600);
    QCOMPARE(clockChange.state, QStringLiteral("Unknown"));
    QVERIFY(!clockChange.omittedGap);
    QVERIFY(domain::assessUsageInterval(15001, active, 15001, 0, 0).omittedGap);
}

void ApplicationUsageFeatureTest::migrationCreatesUsageSchemaWithoutReplacingExistingData()
{
    const QString connection = QStringLiteral("usage-migration-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    QCOMPARE(storage::SchemaMigrator::latestVersion(), 23);

    QSqlQuery fixture(database);
    QVERIFY(fixture.exec(QStringLiteral(
        "INSERT INTO tasks(title) VALUES('kept during usage migration')")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_action_results")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_execution_claims")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_actions")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_conditions")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_executions")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE automation_rules")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE task_automation_executions")));
    QVERIFY(fixture.exec(QStringLiteral("DROP TABLE task_automations")));
    for (const QString &table : {QStringLiteral("usage_segments"),
                                 QStringLiteral("usage_sessions"),
                                 QStringLiteral("usage_tracked_applications"),
                                 QStringLiteral("usage_tracking_settings"),
                                 QStringLiteral("usage_excluded_applications")})
        QVERIFY(fixture.exec(QStringLiteral("DROP TABLE ") + table));
    QVERIFY(fixture.exec(QStringLiteral("DELETE FROM schema_migrations WHERE version>=20")));
    fixture.finish();
    QString diagnostic;
    QVERIFY2(storage::SchemaMigrator::apply(database, &diagnostic), qPrintable(diagnostic));
    QVERIFY(fixture.exec(QStringLiteral(
        "SELECT title FROM tasks WHERE id=1")));
    QVERIFY(fixture.next());
    QCOMPARE(fixture.value(0).toString(), QStringLiteral("kept during usage migration"));
    fixture.finish();
    QVERIFY(fixture.exec(QStringLiteral(
        "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
        "AND name IN ('usage_tracked_applications','usage_sessions','usage_segments',"
        "'usage_tracking_settings','usage_excluded_applications')")));
    QVERIFY(fixture.next());
    QCOMPARE(fixture.value(0).toInt(), 5);
    fixture.finish();

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::checkpointsAggregateAllFourStatesAndUnknownTime()
{
    const QString connection = QStringLiteral("usage-checkpoint-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    const QString appId = QStringLiteral("path:c:/apps/editor.exe");
    const QString sessionId = QStringLiteral("session-1");
    storage::ApplicationUsageCheckpoint batch;
    batch.applications.push_back({appId, QStringLiteral("C:/Apps/editor.exe"),
        QStringLiteral("editor.exe"), QStringLiteral("Editor"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:04:00.000Z")});
    batch.sessions.push_back({sessionId, appId, QStringLiteral("2026-11-01T08:00:00.000Z"),
        QStringLiteral("2026-11-01T08:04:00.000Z"), QStringLiteral("2026-11-01T08:04:00.000Z"),
        QStringLiteral("closed"), 150000, false});
    const auto addSegment = [&](const QString &id, const QString &state,
                                const QString &start, const QString &end, qint64 duration) {
        storage::ApplicationUsageSegment segment;
        segment.segmentId = id;
        segment.sessionId = sessionId;
        segment.applicationId = appId;
        segment.state = state;
        segment.startedUtc = start;
        segment.endedUtc = end;
        segment.localDay = QStringLiteral("2026-11-01");
        segment.localHour = 11;
        segment.durationMs = duration;
        batch.segments.push_back(segment);
    };
    addSegment(QStringLiteral("segment-1"), QStringLiteral("ForegroundFullscreen"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:00:30.000Z"), 30000);
    addSegment(QStringLiteral("segment-2"), QStringLiteral("ForegroundWindowed"),
        QStringLiteral("2026-11-01T08:00:30.000Z"), QStringLiteral("2026-11-01T08:01:00.000Z"), 30000);
    addSegment(QStringLiteral("segment-3"), QStringLiteral("BackgroundVisible"),
        QStringLiteral("2026-11-01T08:01:00.000Z"), QStringLiteral("2026-11-01T08:01:30.000Z"), 30000);
    addSegment(QStringLiteral("segment-4"), QStringLiteral("Minimized"),
        QStringLiteral("2026-11-01T08:01:30.000Z"), QStringLiteral("2026-11-01T08:02:00.000Z"), 30000);
    addSegment(QStringLiteral("segment-5"), QStringLiteral("Unknown"),
        QStringLiteral("2026-11-01T08:02:00.000Z"), QStringLiteral("2026-11-01T08:02:30.000Z"), 30000);
    QVERIFY(repositories.applicationUsage.recordCheckpoint(batch, 0));
    // Replaying a checkpoint is safe: segment identifiers prevent duplicate durations.
    QVERIFY(repositories.applicationUsage.recordCheckpoint(batch, 0));

    QString overviewDiagnostic;
    const QVariantMap overview = repositories.applicationUsage.queryOverview(
        QStringLiteral("2026-11-01"), QStringLiteral("2026-11-01"), {}, {}, {},
        QStringLiteral("total"), &overviewDiagnostic);
    QVERIFY2(overview.contains(QStringLiteral("totalMs")), qPrintable(overviewDiagnostic));
    QCOMPARE(overview.value(QStringLiteral("totalMs")).toLongLong(), 150000);
    QCOMPARE(overview.value(QStringLiteral("foregroundMs")).toLongLong(), 60000);
    QCOMPARE(overview.value(QStringLiteral("fullscreenMs")).toLongLong(), 30000);
    QCOMPARE(overview.value(QStringLiteral("applicationCount")).toInt(), 1);

    const QVariantMap detail = repositories.applicationUsage.queryApplication(
        appId, QStringLiteral("2026-11-01"), QStringLiteral("2026-11-01"), {}, {});
    QCOMPARE(detail.value(QStringLiteral("totalMs")).toLongLong(), 150000);
    QCOMPARE(detail.value(QStringLiteral("foregroundMs")).toLongLong(), 60000);
    QCOMPARE(detail.value(QStringLiteral("sessionCount")).toInt(), 1);
    const QVariantMap distribution = detail.value(QStringLiteral("distribution")).toMap();
    QCOMPARE(distribution.value(QStringLiteral("BackgroundVisible")).toLongLong(), 30000);
    QCOMPARE(distribution.value(QStringLiteral("Minimized")).toLongLong(), 30000);
    QCOMPARE(distribution.value(QStringLiteral("Unknown")).toLongLong(), 30000);

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::eightMinutesOfBackgroundUsageAppearInOverview()
{
    const QString connection = QStringLiteral("usage-background-overview-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    const QString appId = QStringLiteral("path:c:/apps/background-only.exe");
    const QString sessionId = QStringLiteral("background-only-session");
    const QString day = QDate::currentDate().toString(Qt::ISODate);
    storage::ApplicationUsageCheckpoint batch;
    batch.applications.push_back({appId, QStringLiteral("C:/Apps/background-only.exe"),
        QStringLiteral("background-only.exe"), QStringLiteral("Background App"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:08:00.000Z")});
    batch.sessions.push_back({sessionId, appId, QStringLiteral("2026-11-01T08:00:00.000Z"),
        QStringLiteral("2026-11-01T08:08:00.000Z"), QStringLiteral("2026-11-01T08:08:00.000Z"),
        QStringLiteral("closed"), 480000, false});
    batch.segments.push_back({QStringLiteral("background-only-segment"), sessionId, appId,
        QStringLiteral("BackgroundVisible"), QStringLiteral("2026-11-01T08:00:00.000Z"),
        QStringLiteral("2026-11-01T08:08:00.000Z"), day, 11, 480000});
    QVERIFY(repositories.applicationUsage.recordCheckpoint(batch, 0));

    QString overviewDiagnostic;
    const QVariantMap overview = repositories.applicationUsage.queryOverview(
        day, day, {}, {}, {}, QStringLiteral("total"), &overviewDiagnostic);
    QVERIFY2(overview.contains(QStringLiteral("totalMs")), qPrintable(overviewDiagnostic));
    QCOMPARE(overview.value(QStringLiteral("totalMs")).toLongLong(), 480000);
    QCOMPARE(overview.value(QStringLiteral("foregroundMs")).toLongLong(), 0);
    QCOMPARE(overview.value(QStringLiteral("applicationCount")).toLongLong(), 1);
    QCOMPARE(overview.value(QStringLiteral("mostUsed")).toMap()
                 .value(QStringLiteral("name")).toString(), QStringLiteral("Background App"));
    const QVariantList rows = overview.value(QStringLiteral("applications")).toList();
    QCOMPARE(rows.size(), 1);
    QCOMPARE(rows.constFirst().toMap().value(QStringLiteral("totalMs")).toLongLong(), 480000);
    QCOMPARE(rows.constFirst().toMap().value(QStringLiteral("backgroundMs")).toLongLong(), 480000);

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::exclusionsConfigurationRecoveryAndHistoryDeletion()
{
    const QString connection = QStringLiteral("usage-config-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    bool enabled = false;
    int retention = 0;
    QVector<storage::ApplicationUsageExclusion> exclusions;
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QVERIFY(enabled);
    QCOMPARE(retention, 365);
    QVERIFY(exclusions.isEmpty());
    QVERIFY(repositories.applicationUsage.setEnabled(false));
    QVERIFY(repositories.applicationUsage.setRetentionDays(90));
    storage::ApplicationUsageExclusion exclusion{
        QStringLiteral("filename:editor.exe"), {}, QStringLiteral("editor.exe"), true,
        QStringLiteral("2026-11-01T08:00:00.000Z")};
    QString diagnostic;
    QVERIFY2(repositories.applicationUsage.addExclusion(exclusion, &diagnostic),
             qPrintable(diagnostic));
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QVERIFY(!enabled);
    QCOMPARE(retention, 90);
    QCOMPARE(exclusions.size(), 1);
    QVERIFY(exclusions.constFirst().matchByName);
    QVERIFY(repositories.applicationUsage.removeExclusion(exclusion.applicationId));

    const QString appId = QStringLiteral("path:c:/apps/browser.exe");
    storage::ApplicationUsageCheckpoint batch;
    batch.applications.push_back({appId, QStringLiteral("C:/Apps/browser.exe"),
        QStringLiteral("browser.exe"), QStringLiteral("Browser"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:00:15.000Z")});
    batch.sessions.push_back({QStringLiteral("open-session"), appId,
        QStringLiteral("2026-11-01T08:00:00.000Z"), {},
        QStringLiteral("2026-11-01T08:00:15.000Z"), {}, 15000, true});
    QVERIFY2(repositories.applicationUsage.recordCheckpoint(batch, 0, &diagnostic),
             qPrintable(diagnostic));
    QVERIFY(repositories.applicationUsage.recoverInterruptedSessions(
        QStringLiteral("2026-11-01T09:00:00.000Z")));
    QSqlQuery recovered(database);
    QVERIFY(recovered.exec(QStringLiteral(
        "SELECT ended_utc,end_reason,duration_ms FROM usage_sessions WHERE session_id='open-session'")));
    QVERIFY(recovered.next());
    QCOMPARE(recovered.value(0).toString(), QStringLiteral("2026-11-01T08:00:15.000Z"));
    QCOMPARE(recovered.value(1).toString(), QStringLiteral("interrupted"));
    QCOMPARE(recovered.value(2).toLongLong(), 15000);
    recovered.finish();

    const QDate expiredDay = QDate::currentDate().addDays(-400);
    const QString oldStart = QDateTime(expiredDay, QTime(10, 0))
        .toUTC().toString(Qt::ISODateWithMs);
    const QString oldEnd = QDateTime(expiredDay, QTime(10, 1))
        .toUTC().toString(Qt::ISODateWithMs);
    storage::ApplicationUsageCheckpoint expired;
    const QString expiredApplication = QStringLiteral("path:c:/apps/expired.exe");
    expired.applications.push_back({expiredApplication, QStringLiteral("C:/Apps/expired.exe"),
        QStringLiteral("expired.exe"), QStringLiteral("Expired"), oldStart, oldEnd});
    expired.sessions.push_back({QStringLiteral("expired-session"), expiredApplication,
        oldStart, oldEnd, oldEnd, QStringLiteral("closed"), 60000, false});
    expired.segments.push_back({QStringLiteral("expired-segment"),
        QStringLiteral("expired-session"), expiredApplication,
        QStringLiteral("ForegroundWindowed"), oldStart, oldEnd,
        expiredDay.toString(Qt::ISODate), 10, 60000});
    QVERIFY(repositories.applicationUsage.recordCheckpoint(expired, 0));
    QVERIFY(repositories.applicationUsage.setRetentionDays(90));
    QSqlQuery retained(database);
    QVERIFY(retained.exec(QStringLiteral(
        "SELECT COUNT(*) FROM usage_tracked_applications WHERE application_id='path:c:/apps/expired.exe'")));
    QVERIFY(retained.next());
    QCOMPARE(retained.value(0).toInt(), 0);
    retained.finish();

    QVERIFY(repositories.applicationUsage.deleteHistory(appId));
    QVERIFY(recovered.exec(QStringLiteral("SELECT COUNT(*) FROM usage_sessions")));
    QVERIFY(recovered.next());
    QCOMPARE(recovered.value(0).toInt(), 0);
    recovered.finish();
    QVERIFY(recovered.exec(QStringLiteral(
        "SELECT COUNT(*) FROM usage_tracked_applications WHERE application_id='path:c:/apps/browser.exe'")));
    QVERIFY(recovered.next());
    QCOMPARE(recovered.value(0).toInt(), 0);

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::staleCheckpointCannotReopenOrRegressClosedSession()
{
    const QString connection = QStringLiteral("usage-stale-session-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    const QString appId = QStringLiteral("path:c:/apps/session.exe");
    const QString sessionId = QStringLiteral("session-stale-retry");
    QSqlQuery fixture(database);
    QVERIFY(fixture.exec(QStringLiteral(
        "CREATE TRIGGER reject_active_checkpoint BEFORE INSERT ON usage_sessions "
        "WHEN NEW.ended_utc IS NULL BEGIN SELECT RAISE(ABORT,'fixture'); END")));
    storage::ApplicationUsageCheckpoint active;
    active.applications.push_back({appId, QStringLiteral("C:/Apps/session.exe"),
        QStringLiteral("session.exe"), QStringLiteral("Session"),
        QStringLiteral("2026-11-01T08:00:00.000Z"), QStringLiteral("2026-11-01T08:00:15.000Z")});
    active.sessions.push_back({sessionId, appId, QStringLiteral("2026-11-01T08:00:00.000Z"), {},
        QStringLiteral("2026-11-01T08:00:15.000Z"), {}, 15000, true});
    active.segments.push_back({QStringLiteral("segment-before-close"), sessionId, appId,
        QStringLiteral("ForegroundWindowed"), QStringLiteral("2026-11-01T08:00:00.000Z"),
        QStringLiteral("2026-11-01T08:00:15.000Z"), QStringLiteral("2026-11-01"), 8, 15000});
    QVERIFY(!repositories.applicationUsage.recordCheckpoint(active, 365));

    storage::ApplicationUsageCheckpoint closed;
    closed.applications = active.applications;
    closed.sessions.push_back({sessionId, appId, QStringLiteral("2026-11-01T08:00:00.000Z"),
        QStringLiteral("2026-11-01T08:00:30.000Z"), QStringLiteral("2026-11-01T08:00:30.000Z"),
        QStringLiteral("paused"), 30000, false});
    closed.segments.push_back({QStringLiteral("segment-after-close"), sessionId, appId,
        QStringLiteral("ForegroundWindowed"), QStringLiteral("2026-11-01T08:00:15.000Z"),
        QStringLiteral("2026-11-01T08:00:30.000Z"), QStringLiteral("2026-11-01"), 8, 15000});
    QVERIFY(repositories.applicationUsage.recordCheckpoint(closed, 365));
    QVERIFY(fixture.exec(QStringLiteral("DROP TRIGGER reject_active_checkpoint")));

    // A failed in-flight active checkpoint can be restored after the close.
    // Replaying that older snapshot must not reopen or shorten the session.
    QVERIFY(repositories.applicationUsage.recordCheckpoint(active, 365));
    QSqlQuery session(database);
    QVERIFY(session.exec(QStringLiteral(
        "SELECT ended_utc,end_reason,duration_ms FROM usage_sessions WHERE session_id='session-stale-retry'")));
    QVERIFY(session.next());
    QCOMPARE(session.value(0).toString(), QStringLiteral("2026-11-01T08:00:30.000Z"));
    QCOMPARE(session.value(1).toString(), QStringLiteral("paused"));
    QCOMPARE(session.value(2).toLongLong(), qint64(30000));
    session.finish();
    QVERIFY(session.exec(QStringLiteral(
        "SELECT COUNT(*),COALESCE(SUM(duration_ms),0) FROM usage_segments "
        "WHERE session_id='session-stale-retry'")));
    QVERIFY(session.next());
    QCOMPARE(session.value(0).toInt(), 2);
    QCOMPARE(session.value(1).toLongLong(), qint64(30000));
    session.finish();

    // Also guard SQL writes from active-then-closed duplicates in one retry batch.
    storage::ApplicationUsageCheckpoint mixed;
    mixed.sessions = closed.sessions;
    mixed.sessions += active.sessions;
    QVERIFY(repositories.applicationUsage.recordCheckpoint(mixed, 365));
    QVERIFY(session.exec(QStringLiteral(
        "SELECT ended_utc,end_reason,duration_ms FROM usage_sessions WHERE session_id='session-stale-retry'")));
    QVERIFY(session.next());
    QCOMPARE(session.value(0).toString(), QStringLiteral("2026-11-01T08:00:30.000Z"));
    QCOMPARE(session.value(1).toString(), QStringLiteral("paused"));
    QCOMPARE(session.value(2).toLongLong(), qint64(30000));
    session.finish();

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::failedPreferenceWriteLeavesDurableValueAndDataUntouched()
{
    const QString connection = QStringLiteral("usage-failed-preference-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    bool enabled = false;
    int retention = 0;
    QVector<storage::ApplicationUsageExclusion> exclusions;
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QVERIFY(enabled);
    QCOMPARE(retention, 365);

    const QDate expiredDay = QDate::currentDate().addDays(-60);
    const QString oldStart = QDateTime(expiredDay, QTime(10, 0))
        .toUTC().toString(Qt::ISODateWithMs);
    const QString oldEnd = QDateTime(expiredDay, QTime(10, 1))
        .toUTC().toString(Qt::ISODateWithMs);
    storage::ApplicationUsageCheckpoint oldHistory;
    oldHistory.applications.push_back({QStringLiteral("path:c:/apps/old.exe"),
        QStringLiteral("C:/Apps/old.exe"), QStringLiteral("old.exe"), QStringLiteral("Old"),
        oldStart, oldEnd});
    oldHistory.sessions.push_back({QStringLiteral("old-session"), QStringLiteral("path:c:/apps/old.exe"),
        oldStart, oldEnd, oldEnd, QStringLiteral("closed"), 60000, false});
    QVERIFY(repositories.applicationUsage.recordCheckpoint(oldHistory, 365));
    QVERIFY(repositories.applicationUsage.setRetentionDays(90));

    QSqlQuery fixture(database);
    QVERIFY(fixture.exec(QStringLiteral(
        "CREATE TRIGGER reject_short_retention BEFORE UPDATE ON usage_tracking_settings "
        "WHEN NEW.key='retention_days' AND NEW.value='0' BEGIN SELECT RAISE(ABORT,'fixture'); END")));
    QVERIFY(!repositories.applicationUsage.setRetentionDays(0));
    QVERIFY(fixture.exec(QStringLiteral("DROP TRIGGER reject_short_retention")));
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QCOMPARE(retention, 90);
    QVERIFY(fixture.exec(QStringLiteral(
        "SELECT COUNT(*) FROM usage_tracked_applications WHERE application_id='path:c:/apps/old.exe'")));
    QVERIFY(fixture.next());
    QCOMPARE(fixture.value(0).toInt(), 1);
    fixture.finish();

    QVERIFY(fixture.exec(QStringLiteral(
        "CREATE TRIGGER reject_pause BEFORE INSERT ON usage_tracking_settings "
        "WHEN NEW.key='enabled' BEGIN SELECT RAISE(ABORT,'fixture'); END")));
    QVERIFY(!repositories.applicationUsage.setEnabled(false));
    QVERIFY(fixture.exec(QStringLiteral("DROP TRIGGER reject_pause")));
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QVERIFY(enabled);

    // Rapid intent changes persist in order; reloading simulates a fresh service.
    QVERIFY(repositories.applicationUsage.setEnabled(false));
    QVERIFY(repositories.applicationUsage.setEnabled(true));
    QVERIFY(repositories.applicationUsage.setEnabled(false));
    QVERIFY(repositories.applicationUsage.loadConfiguration(&enabled, &retention, &exclusions));
    QVERIFY(!enabled);
    QCOMPARE(retention, 90);

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

void ApplicationUsageFeatureTest::overviewTotalsIncludeApplicationsBeyondVisiblePage()
{
    const QString connection = QStringLiteral("usage-overview-%1")
        .arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    QSqlDatabase database = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connection);
    database.setDatabaseName(QStringLiteral(":memory:"));
    QVERIFY(database.open());
    QVERIFY(storage::SchemaMigrator::apply(database));
    storage::StorageRepositories repositories(database);

    storage::ApplicationUsageCheckpoint batch;
    for (int index = 0; index < 501; ++index) {
        const QString suffix = QStringLiteral("%1").arg(index, 3, 10, QLatin1Char('0'));
        const QString applicationId = QStringLiteral("app:%1").arg(suffix);
        const QString sessionId = QStringLiteral("session:%1").arg(suffix);
        const QString segmentId = QStringLiteral("segment:%1").arg(suffix);
        const qint64 duration = index == 500 ? 2000 : 1000;
        batch.applications.push_back({applicationId, {}, QStringLiteral("app.exe"),
            QStringLiteral("Application %1").arg(suffix),
            QStringLiteral("2026-11-01T08:00:00.000Z"),
            QStringLiteral("2026-11-01T08:01:00.000Z")});
        batch.sessions.push_back({sessionId, applicationId,
            QStringLiteral("2026-11-01T08:00:00.000Z"),
            QStringLiteral("2026-11-01T08:01:00.000Z"),
            QStringLiteral("2026-11-01T08:01:00.000Z"), QStringLiteral("closed"),
            duration, false});
        batch.segments.push_back({segmentId, sessionId, applicationId,
            QStringLiteral("ForegroundFullscreen"),
            QStringLiteral("2026-11-01T08:00:00.000Z"),
            QStringLiteral("2026-11-01T08:01:00.000Z"),
            QStringLiteral("2026-11-01"), 11, duration});
    }
    QString diagnostic;
    QVERIFY2(repositories.applicationUsage.recordCheckpoint(batch, 0, &diagnostic),
             qPrintable(diagnostic));

    QString overviewDiagnostic;
    const QVariantMap overview = repositories.applicationUsage.queryOverview(
        QStringLiteral("2026-11-01"), QStringLiteral("2026-11-01"), {}, {}, {},
        QStringLiteral("name"), &overviewDiagnostic);
    QVERIFY2(overview.contains(QStringLiteral("totalMs")), qPrintable(overviewDiagnostic));
    QCOMPARE(overview.value(QStringLiteral("applicationCount")).toLongLong(), 501);
    QCOMPARE(overview.value(QStringLiteral("applications")).toList().size(), 500);
    QCOMPARE(overview.value(QStringLiteral("totalMs")).toLongLong(), 502000);
    QCOMPARE(overview.value(QStringLiteral("fullscreenMs")).toLongLong(), 502000);
    QCOMPARE(overview.value(QStringLiteral("mostUsed")).toMap().value(QStringLiteral("name")).toString(),
             QStringLiteral("Application 500"));

    database.close();
    database = QSqlDatabase();
    QSqlDatabase::removeDatabase(connection);
}

QTEST_GUILESS_MAIN(ApplicationUsageFeatureTest)
#include "application_usage_feature_test.moc"
