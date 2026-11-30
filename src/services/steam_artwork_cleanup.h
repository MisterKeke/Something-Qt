#pragma once

#include <QString>

namespace something::storage {
class StorageRepositories;
}

namespace something::services {

struct StagedSteamArtwork;

// Call on the serialized storage path, after the ownership mutation.
void removeArtworkIfUnowned(const QString &profileDirectory, const QString &filename,
                            storage::StorageRepositories &repositories);
void removeInstalledArtworkIfUnowned(const QString &profileDirectory,
                                     const StagedSteamArtwork &artwork, bool installedNewFile,
                                     storage::StorageRepositories &repositories);

} // namespace something::services
