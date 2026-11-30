#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <optional>

namespace something::storage {

class WeatherRepository final {
public:
    explicit WeatherRepository(QSqlDatabase &database);
    RepositoryResult<std::optional<WeatherLocation>> load() const;
    RepositoryResult<void> saveLocation(double latitude, double longitude);
    RepositoryResult<void> saveLocationAndForecast(double latitude, double longitude,
                                                   QString forecastJson, QString updatedAt);
    RepositoryResult<void> saveForecast(QString forecastJson, QString updatedAt);
    RepositoryResult<void> clear();
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
