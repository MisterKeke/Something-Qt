#pragma once

#include <QDateTime>
#include <QString>

namespace something::storage::repository_detail {

inline bool validUtcInstant(const QString &value)
{
    if (value.isEmpty() || !value.endsWith(QLatin1Char('Z'))) return false;
    const QDateTime parsed = QDateTime::fromString(value, Qt::ISODateWithMs);
    return parsed.isValid() && parsed.timeSpec() == Qt::UTC;
}

} // namespace something::storage::repository_detail
