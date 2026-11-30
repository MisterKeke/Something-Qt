#pragma once

#include <QString>

namespace something::storage::repository_detail {

inline bool validSource(const QString &source)
{
    return source == QStringLiteral("telegram") || source == QStringLiteral("youtube");
}

} // namespace something::storage::repository_detail
