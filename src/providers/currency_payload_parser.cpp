#include "feature_parsers.h"

#include "feature_json_helpers_p.h"

#include <QJsonArray>
#include <QHash>

#include <algorithm>
#include <utility>

namespace something::providers {
namespace {

using something::domain::CurrencyRate;
using something::domain::CurrencyRates;

using feature_json::invalidResponse;
using feature_json::parseObject;
using feature_json::requiredString;
using feature_json::optionalString;
using feature_json::requiredNumber;

bool parseRateObject(const QJsonObject &object, CurrencyRate *rate)
{
    QString date;
    QString base;
    QString quote;
    double value = 0.0;
    if (!optionalString(object, QStringLiteral("date"), &date)
        || !requiredString(object, QStringLiteral("base"), &base)
        || !requiredString(object, QStringLiteral("quote"), &quote)
        || !requiredNumber(object, QStringLiteral("rate"), &value)) return false;
    base = something::domain::normalizeCurrencyCode(base);
    quote = something::domain::normalizeCurrencyCode(quote);
    if (base.isEmpty() || quote.isEmpty()) return false;
    if (!date.isEmpty()) {
        const QDate parsedDate = QDate::fromString(date, Qt::ISODate);
        if (!parsedDate.isValid() || parsedDate.toString(Qt::ISODate) != date) return false;
    }
    rate->date = date;
    rate->baseCode = base;
    rate->quoteCode = quote;
    rate->rate = value;
    rate->found = true;
    return true;
}

} // namespace

FeatureParseResult<CurrencyRate> parseCurrencyRate(const QByteArray &body,
                                                   const QString &expectedBase,
                                                   const QString &expectedQuote)
{
    FeatureParseResult<CurrencyRate> result;
    const QString base = something::domain::normalizeCurrencyCode(expectedBase);
    const QString quote = something::domain::normalizeCurrencyCode(expectedQuote);
    if (base.isEmpty() || quote.isEmpty()) {
        result.error = invalidResponse();
        return result;
    }
    QJsonObject root;
    if (!parseObject(body, &root)) {
        result.error = invalidResponse();
        return result;
    }
    if (!parseRateObject(root, &result.value)
        || result.value.baseCode != base || result.value.quoteCode != quote) {
        result.error = invalidResponse();
    }
    return result;
}

FeatureParseResult<CurrencyRates> parseCurrencyRates(const QByteArray &body,
                                                     const QString &expectedBase)
{
    FeatureParseResult<CurrencyRates> result;
    const QString base = something::domain::normalizeCurrencyCode(expectedBase);
    if (base.isEmpty()) {
        result.error = invalidResponse();
        return result;
    }
    if (body.isEmpty() || body.size() > 2 * 1024 * 1024) {
        result.error = invalidResponse();
        return result;
    }
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(body, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isArray()) {
        result.error = invalidResponse();
        return result;
    }
    result.value.baseCode = base;
    const QJsonArray array = document.array();
    QHash<QString, int> codeIndex;
    for (const QJsonValue &item : array) {
        if (!item.isObject()) {
            result.error = invalidResponse();
            return result;
        }
        CurrencyRate rate;
        if (!parseRateObject(item.toObject(), &rate)
            || rate.baseCode != base || rate.quoteCode.isEmpty()) {
            result.error = invalidResponse();
            return result;
        }
        rate.quoteCode = something::domain::normalizeCurrencyCode(rate.quoteCode);
        if (rate.quoteCode.isEmpty()) {
            result.error = invalidResponse();
            return result;
        }
        rate.baseCode = base;
        if (result.value.date.isEmpty()) result.value.date = rate.date;
        const auto previous = codeIndex.constFind(rate.quoteCode);
        if (previous == codeIndex.cend()) {
            codeIndex.insert(rate.quoteCode, result.value.rows.size());
            result.value.rows.push_back(std::move(rate));
        } else {
            result.value.rows[*previous] = std::move(rate);
        }
    }
    std::sort(result.value.rows.begin(), result.value.rows.end(),
              [](const CurrencyRate &a, const CurrencyRate &b) {
                  return a.quoteCode < b.quoteCode;
              });
    return result;
}

} // namespace something::providers
