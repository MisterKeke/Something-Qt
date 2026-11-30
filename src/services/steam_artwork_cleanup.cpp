#include "steam_artwork_cleanup.h"

#include "steam_artwork_store.h"
#include "../storage/repositories.h"

namespace something::services {
namespace {

bool artworkIsUnowned(const QString &filename, storage::StorageRepositories &repositories)
{
    const auto price = repositories.steam.hasArtworkFilename(filename);
    if (!price.succeeded() || price.value) return false;
    const auto release = repositories.steamReleases.hasArtworkFilename(filename);
    if (!release.succeeded() || release.value) return false;
    const auto updates = repositories.gameUpdates.hasArtworkFilename(filename);
    if (!updates.succeeded() || updates.value) return false;
    const auto catalog = repositories.steamCatalog.hasArtworkFilename(filename);
    return catalog.succeeded() && !catalog.value;
}

} // namespace

void removeArtworkIfUnowned(const QString &profileDirectory, const QString &filename,
                            storage::StorageRepositories &repositories)
{
    if (filename.isEmpty() || !artworkIsUnowned(filename, repositories)) return;

    QString stagedPath;
    if (SteamArtworkStore::stageDeletion(profileDirectory, filename, &stagedPath)
        && !stagedPath.isEmpty()) {
        SteamArtworkStore::finishDeletion(profileDirectory, stagedPath);
    }
}

void removeInstalledArtworkIfUnowned(const QString &profileDirectory,
                                     const StagedSteamArtwork &artwork, bool installedNewFile,
                                     storage::StorageRepositories &repositories)
{
    if (installedNewFile && artworkIsUnowned(artwork.asset.filename, repositories)) {
        SteamArtworkStore::removeInstalledIfNew(profileDirectory, artwork, true);
    }
}

} // namespace something::services
