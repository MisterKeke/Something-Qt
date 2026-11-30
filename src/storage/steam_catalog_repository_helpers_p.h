#pragma once

#include "repository_types.h"

#include "../domain/steam_game_catalog.h"

#include <QSqlDatabase>

namespace something::storage::repository_detail {

RepositoryResult<void> upsertSteamCatalogDetails(
    QSqlDatabase &database, domain::SteamGameCatalogDetails details);

} // namespace something::storage::repository_detail
