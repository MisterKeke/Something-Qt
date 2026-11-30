#pragma once

#include "repository_types.h"

#include <QSqlQuery>

namespace something::storage::repository_detail {

inline bool validAsset(const AssetMetadata &asset, const QStringList &allowedMimeTypes)
{
    if (asset.filename.isEmpty() || asset.filename == QStringLiteral(".")
        || asset.filename == QStringLiteral("..") || asset.filename.contains(QLatin1Char('/'))
        || asset.filename.contains(QLatin1Char('\\')) || asset.byteSize <= 0
        || !allowedMimeTypes.contains(asset.mimeType)) {
        return false;
    }
    return true;
}

inline void bindAsset(QSqlQuery &query, int firstIndex, const AssetMetadata &asset)
{
    query.bindValue(firstIndex, asset.filename);
    query.bindValue(firstIndex + 1, asset.mimeType);
    query.bindValue(firstIndex + 2, asset.byteSize);
}

} // namespace something::storage::repository_detail
