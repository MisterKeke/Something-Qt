#pragma once

#include "repository_types.h"

#include <QDate>
#include <QSqlDatabase>

#include <functional>

namespace something::storage {

class SteamReleaseRepository final {
public:
    explicit SteamReleaseRepository(QSqlDatabase &database);
    RepositoryResult<QVector<domain::SteamTrackedRelease>> list() const;
    RepositoryResult<QVector<domain::SteamTrackedRelease>> exactDateEvents(
        QDate startDate, QDate endDate,
        const std::function<bool()> &cancellationRequested = {}) const;
    RepositoryResult<domain::SteamTrackedRelease> get(quint32 appId) const;
    RepositoryResult<domain::SteamTrackedRelease> add(
        domain::SteamTrackedRelease release,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> applyRefreshBatch(
        const QVector<SteamReleaseRefreshUpdate> &updates,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> acknowledgeDateChange(quint32 appId);
    RepositoryResult<void> setArtwork(
        quint32 appId, const QString &expectedSourceUrl,
        const domain::SteamReleaseArtworkMetadata &artwork);
    RepositoryResult<bool> hasArtworkFilename(const QString &filename) const;
    RepositoryResult<void> remove(quint32 appId);

private:
    RepositoryResult<domain::SteamTrackedRelease> load(quint32 appId) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
