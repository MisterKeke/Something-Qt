#include "weather_comparison_repository.h"
#include "repository_sql_helpers_p.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <utility>

namespace something::storage {

using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;
using repository_detail::sqlText;

WeatherComparisonRepository::WeatherComparisonRepository(QSqlDatabase &database)
    : m_database(database)
{
}

RepositoryResult<QVector<WeatherComparisonLocation>> WeatherComparisonRepository::load() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral(
            "SELECT geocoding_id,display_name,administrative_area,country,timezone,latitude,longitude,"
            "display_order,COALESCE(forecast_json,''),COALESCE(forecast_updated_at,'') "
            "FROM weather_comparison_cities ORDER BY display_order,identity"))) {
        return failure<QVector<WeatherComparisonLocation>>(queryFailure(query));
    }
    RepositoryResult<QVector<WeatherComparisonLocation>> result;
    while (query.next()) {
        domain::WeatherCity city;
        city.geocodingId = query.value(0).toLongLong();
        city.name = query.value(1).toString();
        city.administrativeArea = query.value(2).toString();
        city.country = query.value(3).toString();
        city.timezone = query.value(4).toString();
        city.latitude = query.value(5).toDouble();
        city.longitude = query.value(6).toDouble();
        city.found = true;
        result.value.push_back(WeatherComparisonLocation{
            std::move(city), query.value(7).toInt(), query.value(8).toString(),
            query.value(9).toString()});
    }
    return result;
}

RepositoryResult<void> WeatherComparisonRepository::add(
    const domain::WeatherCity &city, QString forecastJson, QString forecastUpdatedAt)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const QString identity = domain::stableWeatherCityIdentity(city);
    if (identity.isEmpty() || city.geocodingId < 0
        || city.name.trimmed().isEmpty() || city.name.size() > 120
        || city.administrativeArea.size() > 120 || city.country.size() > 120
        || city.timezone.size() > 100
        || !domain::isValidWeatherCoordinates(city.latitude, city.longitude)
        || (forecastJson.isEmpty() != forecastUpdatedAt.isEmpty())) {
        return failureVoid(domain::ErrorCategory::Validation);
    }

    const auto existing = load();
    if (!existing.succeeded()) return failureVoid(existing.error.category());
    if (existing.value.size() >= 4) return failureVoid(domain::ErrorCategory::Conflict);
    for (const WeatherComparisonLocation &entry : existing.value) {
        if (domain::isSameWeatherLocation(entry.city, city))
            return failureVoid(domain::ErrorCategory::Conflict);
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "INSERT INTO weather_comparison_cities(identity,geocoding_id,display_name,administrative_area,"
        "country,timezone,latitude,longitude,display_order,forecast_json,forecast_updated_at) "
        "VALUES(?,?,?,?,?,?,?,?,?,?,?)"));
    query.addBindValue(identity);
    if (city.geocodingId > 0) query.addBindValue(city.geocodingId);
    else query.addBindValue(QVariant());
    query.addBindValue(city.name.trimmed());
    query.addBindValue(sqlText(city.administrativeArea));
    query.addBindValue(sqlText(city.country));
    query.addBindValue(sqlText(city.timezone));
    query.addBindValue(city.latitude);
    query.addBindValue(city.longitude);
    query.addBindValue(existing.value.size());
    if (forecastJson.isEmpty()) query.addBindValue(QVariant());
    else query.addBindValue(forecastJson);
    if (forecastUpdatedAt.isEmpty()) query.addBindValue(QVariant());
    else query.addBindValue(forecastUpdatedAt);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> WeatherComparisonRepository::replace(
    const QString &identity, const domain::WeatherCity &city,
    QString forecastJson, QString forecastUpdatedAt)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const QString newIdentity = domain::stableWeatherCityIdentity(city);
    if (identity.trimmed().isEmpty() || newIdentity.isEmpty() || city.geocodingId < 0
        || city.name.trimmed().isEmpty() || city.name.size() > 120
        || city.administrativeArea.size() > 120 || city.country.size() > 120
        || city.timezone.size() > 100 || !domain::isValidWeatherCoordinates(city.latitude, city.longitude)
        || forecastJson.isEmpty() || forecastUpdatedAt.isEmpty()) {
        return failureVoid(domain::ErrorCategory::Validation);
    }
    if (!m_database.transaction()) return failureVoid(domain::ErrorCategory::Storage);
    const auto rollback = [this] { m_database.rollback(); };
    const auto existing = load();
    if (!existing.succeeded()) {
        rollback();
        return failureVoid(existing.error.category());
    }
    bool targetFound = false;
    for (const WeatherComparisonLocation &entry : existing.value) {
        const QString existingIdentity = domain::stableWeatherCityIdentity(entry.city);
        if (existingIdentity == identity) {
            targetFound = true;
            continue;
        }
        if (domain::isSameWeatherLocation(entry.city, city)) {
            rollback();
            return failureVoid(domain::ErrorCategory::Conflict);
        }
    }
    if (!targetFound) {
        rollback();
        return failureVoid(domain::ErrorCategory::NotFound);
    }

    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE weather_comparison_cities SET identity=?,geocoding_id=?,display_name=?,"
        "administrative_area=?,country=?,timezone=?,latitude=?,longitude=?,forecast_json=?,"
        "forecast_updated_at=?,updated_at=CURRENT_TIMESTAMP WHERE identity=?"));
    query.addBindValue(newIdentity);
    if (city.geocodingId > 0) query.addBindValue(city.geocodingId);
    else query.addBindValue(QVariant());
    query.addBindValue(city.name.trimmed());
    query.addBindValue(sqlText(city.administrativeArea));
    query.addBindValue(sqlText(city.country));
    query.addBindValue(sqlText(city.timezone));
    query.addBindValue(city.latitude);
    query.addBindValue(city.longitude);
    query.addBindValue(forecastJson);
    query.addBindValue(forecastUpdatedAt);
    query.addBindValue(identity);
    if (!query.exec()) {
        const auto category = queryFailure(query);
        rollback();
        return failureVoid(category);
    }
    if (query.numRowsAffected() != 1) {
        rollback();
        return failureVoid(domain::ErrorCategory::NotFound);
    }
    if (!m_database.commit()) {
        rollback();
        return failureVoid(domain::ErrorCategory::Storage);
    }
    return {};
}

RepositoryResult<void> WeatherComparisonRepository::remove(const QString &identity)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (identity.trimmed().isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    if (!m_database.transaction()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery removeQuery(m_database);
    removeQuery.prepare(QStringLiteral("DELETE FROM weather_comparison_cities WHERE identity=?"));
    removeQuery.addBindValue(identity);
    if (!removeQuery.exec()) {
        m_database.rollback();
        return failureVoid(queryFailure(removeQuery));
    }
    if (removeQuery.numRowsAffected() != 1) {
        m_database.rollback();
        return failureVoid(domain::ErrorCategory::NotFound);
    }
    QSqlQuery listQuery(m_database);
    if (!listQuery.exec(QStringLiteral(
            "SELECT identity FROM weather_comparison_cities ORDER BY display_order,identity"))) {
        m_database.rollback();
        return failureVoid(queryFailure(listQuery));
    }
    QVector<QString> identities;
    while (listQuery.next()) identities.push_back(listQuery.value(0).toString());
    QSqlQuery updateQuery(m_database);
    updateQuery.prepare(QStringLiteral(
        "UPDATE weather_comparison_cities SET display_order=?,updated_at=CURRENT_TIMESTAMP WHERE identity=?"));
    for (qsizetype row = 0; row < identities.size(); ++row) {
        updateQuery.bindValue(0, static_cast<int>(row));
        updateQuery.bindValue(1, identities.at(row));
        if (!updateQuery.exec()) {
            const auto category = queryFailure(updateQuery);
            m_database.rollback();
            return failureVoid(category);
        }
    }
    if (!m_database.commit()) {
        m_database.rollback();
        return failureVoid(domain::ErrorCategory::Storage);
    }
    return {};
}

RepositoryResult<void> WeatherComparisonRepository::reorder(
    const QVector<QString> &orderedIdentities)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    const auto existing = load();
    if (!existing.succeeded()) return failureVoid(existing.error.category());
    if (orderedIdentities.size() != existing.value.size() || orderedIdentities.size() > 4)
        return failureVoid(domain::ErrorCategory::Validation);
    QSet<QString> requested;
    for (const QString &identity : orderedIdentities) {
        if (identity.trimmed().isEmpty() || requested.contains(identity))
            return failureVoid(domain::ErrorCategory::Validation);
        requested.insert(identity);
    }
    for (const WeatherComparisonLocation &entry : existing.value) {
        if (!requested.contains(domain::stableWeatherCityIdentity(entry.city)))
            return failureVoid(domain::ErrorCategory::Conflict);
    }

    if (!m_database.transaction()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE weather_comparison_cities SET display_order=?,updated_at=CURRENT_TIMESTAMP WHERE identity=?"));
    for (qsizetype row = 0; row < orderedIdentities.size(); ++row) {
        query.bindValue(0, static_cast<int>(row));
        query.bindValue(1, orderedIdentities.at(row));
        if (!query.exec() || query.numRowsAffected() != 1) {
            const auto category = query.lastError().isValid()
                ? queryFailure(query) : domain::ErrorCategory::Conflict;
            m_database.rollback();
            return failureVoid(category);
        }
    }
    if (!m_database.commit()) {
        m_database.rollback();
        return failureVoid(domain::ErrorCategory::Storage);
    }
    return {};
}

RepositoryResult<void> WeatherComparisonRepository::saveForecast(
    const QString &identity, QString forecastJson, QString forecastUpdatedAt)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (identity.trimmed().isEmpty() || forecastJson.isEmpty() || forecastUpdatedAt.isEmpty())
        return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral(
        "UPDATE weather_comparison_cities SET forecast_json=?,forecast_updated_at=?,"
        "updated_at=CURRENT_TIMESTAMP WHERE identity=?"));
    query.addBindValue(forecastJson);
    query.addBindValue(forecastUpdatedAt);
    query.addBindValue(identity);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
                                        : failureVoid(domain::ErrorCategory::NotFound);
}

} // namespace something::storage
