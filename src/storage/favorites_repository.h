#pragma once

#include "repository_types.h"

#include <QSqlDatabase>

#include <optional>

namespace something::storage {

class FavoritesRepository final {
public:
    explicit FavoritesRepository(QSqlDatabase &database);
    RepositoryResult<QVector<FavoriteCategory>> categories(QString source) const;
    RepositoryResult<FavoriteCategory> createCategory(QString source, QString name, QString color);
    RepositoryResult<FavoriteCategory> updateCategory(qint64 id, QString source,
                                                       QString name, QString color);
    RepositoryResult<void> reorderCategories(QString source, const QVector<qint64> &orderedIds);
    RepositoryResult<FavoriteCategoryDeleteResult> removeCategory(
        qint64 id, QString mode = QStringLiteral("unassign"),
        std::optional<qint64> targetCategoryId = std::nullopt);
    RepositoryResult<QVector<Favorite>> favorites(QString source) const;
    RepositoryResult<void> addFavorite(QString source, QString sourceId, QString username);
    RepositoryResult<void> assignFavoriteCategory(QString source, QString sourceId,
                                                  std::optional<qint64> categoryId);
    RepositoryResult<void> removeFavorite(QString source, QString sourceId);
private:
    QSqlDatabase &m_database;
};

} // namespace something::storage
