#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <functional>
#include <optional>

namespace something::storage {

class FavoriteNewsRepository final {
public:
    explicit FavoriteNewsRepository(QSqlDatabase &database);
    RepositoryResult<void> recordAppOpen(QString now, QString retentionCutoff);
    RepositoryResult<std::optional<FavoriteCheckpoint>> checkpoint(QString source, QString sourceId) const;
    RepositoryResult<void> saveCheckpoint(const FavoriteCheckpoint &checkpoint);
    RepositoryResult<bool> hasSeen(QString source, QString sourceId, QString itemId) const;
    RepositoryResult<bool> sourceHasSeenItems(QString source, QString sourceId) const;
    RepositoryResult<void> saveSeen(const QVector<FavoriteNewsItem> &items);
    RepositoryResult<void> saveNews(const QVector<FavoriteNewsItem> &items);
    RepositoryResult<QVector<FavoriteNewsItem>> recentNews(int limit) const;
    RepositoryResult<QVector<FavoriteNewsItem>> newsForScan(QString scanStartedAt, int limit) const;
    RepositoryResult<void> saveScanState(const FavoriteNewsState &state);
    RepositoryResult<std::optional<FavoriteNewsState>> scanState() const;
    RepositoryResult<void> pruneBefore(QString discoveredBefore);
    RepositoryResult<QVector<FavoriteNewsItem>> commitScan(
        const FavoriteNewsScanCommit &scan,
        const std::function<bool()> &cancellationRequested = {});
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
