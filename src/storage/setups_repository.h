#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

namespace something::storage {

class SetupsRepository final {
public:
    explicit SetupsRepository(QSqlDatabase &database);
    RepositoryResult<QVector<Setup>> list() const;
    RepositoryResult<Setup> get(qint64 id) const;
    RepositoryResult<Setup> save(Setup setup, bool removeIcon = false);
    RepositoryResult<void> setIcon(qint64 setupId, const AssetMetadata &asset);
    RepositoryResult<void> removeIcon(qint64 setupId);
    RepositoryResult<void> remove(qint64 id);
private:
    RepositoryResult<Setup> load(qint64 id) const;
    QSqlDatabase &m_database;
};

} // namespace something::storage
