#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

namespace something::storage {

class WeatherComparisonRepository final {
public:
    explicit WeatherComparisonRepository(QSqlDatabase &database);
    RepositoryResult<QVector<WeatherComparisonLocation>> load() const;
    RepositoryResult<void> add(const domain::WeatherCity &city,
                               QString forecastJson, QString forecastUpdatedAt);
    RepositoryResult<void> replace(const QString &identity,
                                  const domain::WeatherCity &city,
                                  QString forecastJson, QString forecastUpdatedAt);
    RepositoryResult<void> remove(const QString &identity);
    RepositoryResult<void> reorder(const QVector<QString> &orderedIdentities);
    RepositoryResult<void> saveForecast(const QString &identity,
                                        QString forecastJson, QString forecastUpdatedAt);
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
