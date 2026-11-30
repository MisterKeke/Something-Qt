#include "weather_repository.h"
#include "repository_sql_helpers_p.h"

#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

#include <cmath>
#include <optional>

namespace something::storage {

using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;

WeatherRepository::WeatherRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<std::optional<WeatherLocation>> WeatherRepository::load() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT latitude,longitude,created_at,updated_at,COALESCE(forecast_json,''),COALESCE(forecast_updated_at,'') FROM saved_weather WHERE id=1")))
        return failure<std::optional<WeatherLocation>>(queryFailure(query));
    RepositoryResult<std::optional<WeatherLocation>> result;
    if (query.next()) result.value = WeatherLocation{query.value(0).toDouble(), query.value(1).toDouble(),
        query.value(2).toString(), query.value(3).toString(), query.value(4).toString(), query.value(5).toString()};
    return result;
}

RepositoryResult<void> WeatherRepository::saveLocation(double latitude, double longitude)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || latitude < -90 || latitude > 90
        || longitude < -180 || longitude > 180) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO saved_weather(id,latitude,longitude) VALUES(1,?,?) ON CONFLICT(id) DO UPDATE SET latitude=excluded.latitude,longitude=excluded.longitude,updated_at=CURRENT_TIMESTAMP,forecast_json=CASE WHEN saved_weather.latitude<>excluded.latitude OR saved_weather.longitude<>excluded.longitude THEN NULL ELSE saved_weather.forecast_json END,forecast_updated_at=CASE WHEN saved_weather.latitude<>excluded.latitude OR saved_weather.longitude<>excluded.longitude THEN NULL ELSE saved_weather.forecast_updated_at END"));
    query.addBindValue(latitude);
    query.addBindValue(longitude);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> WeatherRepository::saveLocationAndForecast(double latitude,
                                                                  double longitude,
                                                                  QString forecastJson,
                                                                  QString updatedAt)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (!std::isfinite(latitude) || !std::isfinite(longitude) || latitude < -90 || latitude > 90
        || longitude < -180 || longitude > 180 || forecastJson.isEmpty() || updatedAt.isEmpty()) {
        return failureVoid(domain::ErrorCategory::Validation);
    }
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO saved_weather(id,latitude,longitude,forecast_json,forecast_updated_at) VALUES(1,?,?,?,?) ON CONFLICT(id) DO UPDATE SET latitude=excluded.latitude,longitude=excluded.longitude,updated_at=CURRENT_TIMESTAMP,forecast_json=excluded.forecast_json,forecast_updated_at=excluded.forecast_updated_at"));
    query.addBindValue(latitude);
    query.addBindValue(longitude);
    query.addBindValue(forecastJson);
    query.addBindValue(updatedAt);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> WeatherRepository::saveForecast(QString forecastJson, QString updatedAt)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (forecastJson.isEmpty() || updatedAt.isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE saved_weather SET forecast_json=?,forecast_updated_at=? WHERE id=1"));
    query.addBindValue(forecastJson);
    query.addBindValue(updatedAt);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{} : failureVoid(domain::ErrorCategory::NotFound);
}

RepositoryResult<void> WeatherRepository::clear()
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("DELETE FROM saved_weather WHERE id=1"))) return failureVoid(queryFailure(query));
    return {};
}

} // namespace something::storage
