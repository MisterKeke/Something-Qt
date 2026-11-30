#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <functional>

namespace something::storage {

class SteamRepository final {
public:
    explicit SteamRepository(QSqlDatabase &database);
    RepositoryResult<SteamSettings> settings() const;
    RepositoryResult<void> setCountry(QString countryCode);
    RepositoryResult<QVector<SteamGame>> list() const;
    RepositoryResult<SteamGame> get(qint64 id) const;
    RepositoryResult<QVector<SteamPriceHistoryMarket>> priceHistoryMarkets(
        qint64 gameId,
        const std::function<bool()> &cancellationRequested = {}) const;
    RepositoryResult<SteamPriceHistorySnapshot> priceHistory(
        qint64 gameId, QString countryCode, QString currencyCode,
        SteamPriceHistoryRange range,
        const std::function<bool()> &cancellationRequested = {}) const;
    RepositoryResult<SteamGame> add(
        SteamGame game,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<SteamGame> updateRefresh(
        SteamGame game,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> applyRefreshBatch(
        const QVector<SteamRefreshUpdate> &updates,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> setArtwork(qint64 gameId, const AssetMetadata &asset);
    RepositoryResult<void> removeArtwork(qint64 gameId);
    RepositoryResult<bool> hasArtworkFilename(const QString &filename) const;
    RepositoryResult<void> remove(qint64 id);
private:
    RepositoryResult<SteamGame> load(qint64 id) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
