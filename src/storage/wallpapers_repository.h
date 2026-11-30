#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <functional>

namespace something::storage {

class WallpapersRepository final {
public:
    explicit WallpapersRepository(QSqlDatabase &database);
    RepositoryResult<QVector<Wallpaper>> list() const;
    RepositoryResult<void> add(const Wallpaper &wallpaper);
    RepositoryResult<void> addAndSelect(
        const Wallpaper &wallpaper, QString selection,
        const std::function<bool()> &cancellationRequested = {});
    RepositoryResult<void> remove(QString id,
                                  const std::function<bool()> &cancellationRequested = {});
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
