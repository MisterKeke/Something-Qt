#pragma once

#include "../domain/app_error.h"

#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>
#include <optional>

namespace something::providers::feature_json {

inline something::domain::AppError invalidResponse()
{
    return something::domain::AppError(something::domain::ErrorCategory::InvalidResponse);
}

inline bool parseObject(const QByteArray &body, QJsonObject *object)
{
    if (!object || body.isEmpty() || body.size() > 2 * 1024 * 1024) return false;
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) return false;
    *object = document.object();
    return true;
}

inline bool requiredString(const QJsonObject &object, const QString &key, QString *value)
{
    const QJsonValue field = object.value(key);
    if (!field.isString()) return false;
    *value = field.toString();
    return true;
}

inline bool optionalString(const QJsonObject &object, const QString &key, QString *value)
{
    const QJsonValue field = object.value(key);
    if (field.isUndefined() || field.isNull()) {
        value->clear();
        return true;
    }
    if (!field.isString()) return false;
    *value = field.toString();
    return true;
}
inline bool requiredNumber(const QJsonObject &object, const QString &key, double *value)
{
    const QJsonValue field = object.value(key);
    if (!field.isDouble() || !std::isfinite(field.toDouble())) return false;
    *value = field.toDouble();
    return true;
}

inline bool optionalNumber(const QJsonObject &object, const QString &key,
                    std::optional<double> *value)
{
    const QJsonValue field = object.value(key);
    if (field.isUndefined() || field.isNull()) {
        value->reset();
        return true;
    }
    if (!field.isDouble() || !std::isfinite(field.toDouble())) return false;
    *value = field.toDouble();
    return true;
}

} // namespace something::providers::feature_json
