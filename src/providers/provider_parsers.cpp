#include "provider_parsers.h"

#include "provider_parse_helpers_p.h"

#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>

#include <cmath>

namespace something::providers {
namespace {

using parse_helpers::invalidPayload;
using parse_helpers::kMaximumProviderPayloadBytes;

} // namespace

bool ProviderJsonObject::parse(const QByteArray &body,
                               ProviderJsonObject *result,
                               something::domain::AppError *error)
{
    if (error) {
        *error = {};
    }
    if (!result || body.isEmpty() || body.size() > kMaximumProviderPayloadBytes) {
        if (error) {
            *error = invalidPayload();
        }
        return false;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        if (error) {
            *error = invalidPayload();
        }
        return false;
    }
    result->m_object = document.object();
    return true;
}

JsonField<QString> ProviderJsonObject::string(const QString &key) const
{
    const QJsonValue value = m_object.value(key);
    if (!m_object.contains(key)) return {};
    if (!value.isString()) return {JsonFieldState::WrongType, {}};
    return {JsonFieldState::Present, value.toString()};
}

JsonField<double> ProviderJsonObject::number(const QString &key) const
{
    const QJsonValue value = m_object.value(key);
    if (!m_object.contains(key)) return {};
    if (!value.isDouble() || !std::isfinite(value.toDouble())) {
        return {JsonFieldState::WrongType, 0.0};
    }
    return {JsonFieldState::Present, value.toDouble()};
}

JsonField<bool> ProviderJsonObject::boolean(const QString &key) const
{
    const QJsonValue value = m_object.value(key);
    if (!m_object.contains(key)) return {};
    if (!value.isBool()) return {JsonFieldState::WrongType, false};
    return {JsonFieldState::Present, value.toBool()};
}

JsonField<QJsonObject> ProviderJsonObject::object(const QString &key) const
{
    const QJsonValue value = m_object.value(key);
    if (!m_object.contains(key)) return {};
    if (!value.isObject()) return {JsonFieldState::WrongType, {}};
    return {JsonFieldState::Present, value.toObject()};
}

JsonField<QJsonArray> ProviderJsonObject::array(const QString &key) const
{
    const QJsonValue value = m_object.value(key);
    if (!m_object.contains(key)) return {};
    if (!value.isArray()) return {JsonFieldState::WrongType, {}};
    return {JsonFieldState::Present, value.toArray()};
}

} // namespace something::providers
