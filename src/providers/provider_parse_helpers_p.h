#pragma once

#include "../domain/app_error.h"

#include <QUrl>

namespace something::providers::parse_helpers {

using ErrorCategory = something::domain::ErrorCategory;
inline constexpr qsizetype kMaximumProviderPayloadBytes = 2 * 1024 * 1024;

inline something::domain::AppError invalidPayload()
{
    return something::domain::AppError(ErrorCategory::InvalidResponse);
}

inline bool isSafeHttpsUrl(const QString &raw, QString *normalized = nullptr)
{
    const QUrl url(raw, QUrl::StrictMode);
    if (!url.isValid() || url.scheme().compare(QStringLiteral("https"), Qt::CaseInsensitive) != 0 ||
        url.host().isEmpty() || !url.userInfo().isEmpty()) {
        return false;
    }
    if (normalized) {
        *normalized = url.toString(QUrl::FullyEncoded);
    }
    return true;
}

} // namespace something::providers::parse_helpers
