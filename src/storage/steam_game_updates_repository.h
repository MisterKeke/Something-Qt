#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <functional>
#include <optional>

namespace something::storage {

class SteamGameUpdatesRepository final {
public:
    static constexpr int maximumArticlesPerGame = 250;
    static constexpr int maximumArticlesOverall = 3000;
    static constexpr int maximumArticleContentCharacters = 6000;
    static constexpr int maximumNewsPageSize = 100;

    explicit SteamGameUpdatesRepository(QSqlDatabase &database);
    RepositoryResult<QVector<domain::SteamGameUpdateFollow>> list(
        const std::function<bool()> &cancellationRequested = {}) const;
    RepositoryResult<domain::SteamGameUpdateFollow> get(quint32 appId) const;
    RepositoryResult<domain::SteamGameUpdateFollow> add(
        domain::SteamGameUpdateFollow follow,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<domain::SteamGameUpdateFollow> setOwnershipStatus(
        quint32 appId, domain::SteamGameUpdateOwnershipStatus status);
    RepositoryResult<domain::SteamGameUpdateFollow> recordNewsCheck(
        quint32 appId, QString attemptedAtUtc, bool succeeded, QString safeError);
    RepositoryResult<void> setArtwork(
        quint32 appId, const QString &expectedSourceUrl,
        const domain::SteamGameUpdateArtworkMetadata &artwork);
    RepositoryResult<bool> hasArtworkFilename(const QString &filename) const;
    RepositoryResult<SteamGameUpdateNewsPage> newsPage(
        std::optional<quint32> appId, bool unreadOnly, QString titleQuery, int pageSize,
        const SteamGameUpdateNewsCursor &before = {},
        const std::function<bool()> &cancellationRequested = {}) const;
    RepositoryResult<std::optional<qint64>> oldestNewsPublishedAt(quint32 appId) const;
    RepositoryResult<QHash<quint32, int>> unreadNewsCounts() const;
    RepositoryResult<SteamGameUpdateNewsUpsertResult> upsertNewsPage(
        quint32 appId, const QVector<domain::SteamNewsArticle> &articles,
        const QString &discoveredAtUtc,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> setNewsRead(quint32 appId, const QString &newsId, bool isRead);
    RepositoryResult<int> setAllNewsRead(quint32 appId, bool isRead);
    RepositoryResult<void> remove(quint32 appId);

private:
    RepositoryResult<domain::SteamGameUpdateFollow> load(quint32 appId) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
