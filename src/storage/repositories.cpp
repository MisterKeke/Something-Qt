#include "repositories.h"

namespace something::storage {

StorageRepositories::StorageRepositories(QSqlDatabase &database)
    : tasks(database)
    , taskHistory(database)
    , taskAutomations(database)
    , automations(database)
    , scheduling(database)
    , currencies(database)
    , favorites(database)
    , news(database)
    , weather(database)
    , weatherComparison(database)
    , preferences(database)
    , applications(database)
    , setups(database)
    , wallpapers(database)
    , steamCatalog(database)
    , steamCollections(database)
    , steam(database)
    , steamReleases(database)
    , gameUpdates(database)
    , dataImport(database)
    , applicationUsage(database)
    , universalSearch(database)
{
}

} // namespace something::storage
