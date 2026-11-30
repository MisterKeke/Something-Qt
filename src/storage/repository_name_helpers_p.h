#pragma once

#include <QRegularExpression>
#include <QString>

#include <utility>

namespace something::storage::repository_detail {

inline bool normalizeCategoryColor(QString value, QString *normalized)
{
    value = value.trimmed().toLower();
    if (value.isEmpty()) {
        normalized->clear();
        return true;
    }
    static const QRegularExpression sixDigit(QStringLiteral("^#[0-9a-f]{6}$"));
    static const QRegularExpression threeDigit(QStringLiteral("^#[0-9a-f]{3}$"));
    if (threeDigit.match(value).hasMatch()) {
        *normalized = QStringLiteral("#") + value[1] + value[1] + value[2] + value[2] + value[3] + value[3];
        return true;
    }
    if (!sixDigit.match(value).hasMatch()) return false;
    *normalized = std::move(value);
    return true;
}

inline QString normalizedName(const QString &value)
{
    return value.trimmed().toCaseFolded();
}

} // namespace something::storage::repository_detail
