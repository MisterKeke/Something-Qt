#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

namespace something::storage {

class PreferencesRepository final {
public:
    explicit PreferencesRepository(QSqlDatabase &database);
    RepositoryResult<QString> get(QString key) const;
    RepositoryResult<void> set(QString key, QString value);
    RepositoryResult<int> weekStart() const;
    RepositoryResult<void> setWeekStart(int sundayZero);
    RepositoryResult<bool> gameReleasesVisibleInCalendar() const;
    RepositoryResult<void> setGameReleasesVisibleInCalendar(bool visible);
    RepositoryResult<QString> selectedWallpaper() const;
    RepositoryResult<void> setSelectedWallpaper(QString wallpaperId);
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
