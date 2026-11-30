#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

namespace something::storage {

class SteamGameCatalogRepository final {
public:
    explicit SteamGameCatalogRepository(QSqlDatabase &database);
    RepositoryResult<QVector<domain::SteamGameCatalogEntry>> list() const;
    RepositoryResult<domain::SteamGameCatalogEntry> get(quint32 appId) const;
    RepositoryResult<domain::SteamGameCatalogEntry> upsert(
        domain::SteamGameCatalogDetails details);
    RepositoryResult<void> setArtwork(
        quint32 appId, const QString &expectedSourceUrl,
        const domain::SteamGameCatalogArtwork &artwork);
    RepositoryResult<bool> hasArtworkFilename(const QString &filename) const;
    RepositoryResult<void> remove(quint32 appId);

private:
    RepositoryResult<domain::SteamGameCatalogEntry> load(quint32 appId) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
