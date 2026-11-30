#pragma once

#include "repository_types.h"

#include "../domain/steam_game_catalog.h"

#include <QSqlDatabase>

namespace something::storage::repository_detail {

// Both writes use the supplied connection and the caller's transaction, if active.
RepositoryResult<void> upsertSteamCatalogDetails(
    QSqlDatabase &database, domain::SteamGameCatalogDetails details);

RepositoryResult<void> setSteamCatalogArtwork(
    QSqlDatabase &database, quint32 appId, const QString &expectedSourceUrl,
    const domain::SteamGameCatalogArtwork &artwork);

} // namespace something::storage::repository_detail
