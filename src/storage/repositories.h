#pragma once

#include "application_usage_repository.h"
#include "data_import_repository.h"
#include "desktop_applications_repository.h"
#include "favorite_news_repository.h"
#include "favorites_repository.h"
#include "preferences_repository.h"
#include "repository_types.h"
#include "scheduling_repository.h"
#include "setups_repository.h"
#include "steam_game_catalog_repository.h"
#include "steam_game_updates_repository.h"
#include "steam_price_repository.h"
#include "steam_release_repository.h"
#include "task_automation_repository.h"
#include "task_history_repository.h"
#include "task_repository.h"
#include "wallpapers_repository.h"
#include "weather_comparison_repository.h"
#include "weather_repository.h"

#include <QDate>
#include <QSqlDatabase>
#include <QVariantList>

#include <functional>

namespace something::storage {

class AutomationRepository final {
public:
    explicit AutomationRepository(QSqlDatabase &database);
    RepositoryResult<QVector<AutomationRule>> rules() const;
    RepositoryResult<AutomationRule> loadRule(const QString &ruleId) const;
    RepositoryResult<AutomationRule> saveRule(AutomationRule rule, qint64 expectedRevision);
    RepositoryResult<void> removeRule(const QString &ruleId);
    RepositoryResult<QHash<QString, QStringList>> claimedOverdueRules(
        const QStringList &eventIds) const;
    RepositoryResult<bool> insertExecution(const QString &executionId,
        const QString &ruleId, const QString &ruleName, const AutomationEvent &event,
        const QString &requestedAtUtc);
    RepositoryResult<void> updateExecution(const QString &executionId, QString status,
        QString startedAtUtc, QString finishedAtUtc, QString errorMessage);
    RepositoryResult<void> recordActionResult(const QString &executionId,
        const AutomationAction &action, QString startedAtUtc, QString finishedAtUtc,
        QString status, QString errorMessage);
    RepositoryResult<QVariantList> history(const QString &ruleId, const QString &status,
        const QString &triggerType, const QString &startUtc, const QString &endExclusiveUtc,
        int limit, int offset) const;
    RepositoryResult<int> cancelUnfinished(QString finishedAtUtc);
    RepositoryResult<int> pruneHistory(QString finishedBeforeUtc);

private:
    RepositoryResult<QVector<AutomationRule>> loadRules(const QString &ruleId) const;
    QSqlDatabase &m_database;
};

class CurrencyFavoritesRepository final {
public:
    explicit CurrencyFavoritesRepository(QSqlDatabase &database);
    RepositoryResult<QVector<CurrencyPair>> list() const;
    RepositoryResult<void> add(QString baseCode, QString quoteCode);
    RepositoryResult<void> remove(QString baseCode, QString quoteCode);
private:
    QSqlDatabase &m_database;
};

class SteamCollectionsRepository final {
public:
    explicit SteamCollectionsRepository(QSqlDatabase &database);
    RepositoryResult<QVector<domain::SteamCollection>> list() const;
    RepositoryResult<domain::SteamCollection> get(qint64 collectionId) const;
    RepositoryResult<domain::SteamCollection> create(
        domain::SteamCollectionInput input);
    RepositoryResult<domain::SteamCollection> update(
        qint64 collectionId, domain::SteamCollectionInput input);
    RepositoryResult<void> reorder(const QVector<qint64> &orderedIds);
    RepositoryResult<SteamCollectionDeleteResult> remove(qint64 collectionId);
    RepositoryResult<QVector<domain::SteamCollectionGameEntry>> games(
        qint64 collectionId) const;
    RepositoryResult<QVector<domain::SteamCollectionGameEntry>> allGames() const;
    RepositoryResult<domain::SteamCollectionGameEntry> addGame(
        qint64 collectionId, domain::SteamGameCatalogDetails catalogDetails,
        domain::SteamCollectionGameInput input);
    RepositoryResult<domain::SteamCollectionGameEntry> updateGame(
        qint64 collectionId, domain::SteamCollectionGameInput input);
    RepositoryResult<domain::SteamCollectionGameEntry> copyGame(
        qint64 sourceCollectionId, qint64 targetCollectionId, quint32 appId);
    RepositoryResult<domain::SteamCollectionGameEntry> moveGame(
        qint64 sourceCollectionId, qint64 targetCollectionId, quint32 appId);
    RepositoryResult<void> removeGame(qint64 collectionId, quint32 appId);

private:
    RepositoryResult<domain::SteamCollection> load(qint64 collectionId) const;
    RepositoryResult<domain::SteamCollectionGameEntry> loadGame(
        qint64 collectionId, quint32 appId) const;
    QSqlDatabase &m_database;
};

class UniversalSearchRepository final {
public:
    explicit UniversalSearchRepository(QSqlDatabase &database);
    RepositoryResult<QVariantList> search(
        const QString &query,
        const std::function<bool()> &cancellationRequested = {}) const;

private:
    QSqlDatabase &m_database;
};

// Constructed only by StorageWorker after migration. It is never passed across
// threads; callers submit value-only commands to the worker.
class StorageRepositories final {
public:
    explicit StorageRepositories(QSqlDatabase &database);
    TaskRepository tasks;
    TaskHistoryRepository taskHistory;
    TaskAutomationRepository taskAutomations;
    AutomationRepository automations;
    SchedulingRepository scheduling;
    CurrencyFavoritesRepository currencies;
    FavoritesRepository favorites;
    FavoriteNewsRepository news;
    WeatherRepository weather;
    WeatherComparisonRepository weatherComparison;
    PreferencesRepository preferences;
    DesktopApplicationsRepository applications;
    SetupsRepository setups;
    WallpapersRepository wallpapers;
    SteamGameCatalogRepository steamCatalog;
    SteamCollectionsRepository steamCollections;
    SteamRepository steam;
    SteamReleaseRepository steamReleases;
    SteamGameUpdatesRepository gameUpdates;
    DataImportRepository dataImport;
    ApplicationUsageRepository applicationUsage;
    UniversalSearchRepository universalSearch;
};

} // namespace something::storage
