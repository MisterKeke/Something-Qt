#include "preferences_repository.h"
#include "repository_sql_helpers_p.h"

#include <QSet>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>

namespace something::storage {

using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::queryFailure;

PreferencesRepository::PreferencesRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<QString> PreferencesRepository::get(QString key) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    key = key.trimmed();
    static const QSet<QString> retainedKeys{
        QStringLiteral("tasks.week_start"), QStringLiteral("appearance.selected_wallpaper"),
        QStringLiteral("calendar.game_releases_visible"),
        QStringLiteral("automation.paused"),
        QStringLiteral("favorite_updates.previous_opened_at"),
        QStringLiteral("favorite_updates.current_opened_at"),
        QStringLiteral("favorite_updates.previous_refresh_at"),
        QStringLiteral("favorite_updates.last_refresh_at")
    };
    if (!retainedKeys.contains(key)) return failure<QString>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT value FROM preferences WHERE key=?"));
    query.addBindValue(key);
    if (!query.exec()) return failure<QString>(queryFailure(query));
    if (!query.next()) return failure<QString>(domain::ErrorCategory::NotFound);
    RepositoryResult<QString> result;
    result.value = query.value(0).toString();
    return result;
}

RepositoryResult<void> PreferencesRepository::set(QString key, QString value)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    key = key.trimmed();
    static const QSet<QString> retainedKeys{
        QStringLiteral("tasks.week_start"), QStringLiteral("appearance.selected_wallpaper"),
        QStringLiteral("calendar.game_releases_visible"),
        QStringLiteral("favorite_updates.previous_opened_at"),
        QStringLiteral("favorite_updates.current_opened_at"),
        QStringLiteral("favorite_updates.previous_refresh_at"),
        QStringLiteral("favorite_updates.last_refresh_at")
    };
    if (!retainedKeys.contains(key)) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO preferences(key,value) VALUES(?,?) ON CONFLICT(key) DO UPDATE SET value=excluded.value"));
    query.addBindValue(key);
    query.addBindValue(value);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<int> PreferencesRepository::weekStart() const
{
    const auto result = get(QStringLiteral("tasks.week_start"));
    if (result.error.category() == domain::ErrorCategory::NotFound) {
        RepositoryResult<int> fallback;
        fallback.value = 1; // observed default: Monday
        return fallback;
    }
    if (!result.succeeded()) return failure<int>(result.error.category());
    bool ok = false;
    const int value = result.value.toInt(&ok);
    if (!ok || value < 0 || value > 6) {
        RepositoryResult<int> fallback;
        fallback.value = 1;
        return fallback;
    }
    RepositoryResult<int> parsed;
    parsed.value = value;
    return parsed;
}

RepositoryResult<void> PreferencesRepository::setWeekStart(int sundayZero)
{
    if (sundayZero < 0 || sundayZero > 6) return failureVoid(domain::ErrorCategory::Validation);
    return set(QStringLiteral("tasks.week_start"), QString::number(sundayZero));
}

RepositoryResult<bool> PreferencesRepository::gameReleasesVisibleInCalendar() const
{
    const auto stored = get(QStringLiteral("calendar.game_releases_visible"));
    if (stored.error.category() == domain::ErrorCategory::NotFound) {
        RepositoryResult<bool> fallback;
        fallback.value = true;
        return fallback;
    }
    if (!stored.succeeded()) return failure<bool>(stored.error.category());
    if (stored.value == QStringLiteral("1")) {
        RepositoryResult<bool> visible;
        visible.value = true;
        return visible;
    }
    if (stored.value == QStringLiteral("0")) {
        RepositoryResult<bool> hidden;
        hidden.value = false;
        return hidden;
    }
    return failure<bool>(domain::ErrorCategory::Storage);
}

RepositoryResult<void> PreferencesRepository::setGameReleasesVisibleInCalendar(bool visible)
{
    return set(QStringLiteral("calendar.game_releases_visible"),
               visible ? QStringLiteral("1") : QStringLiteral("0"));
}

RepositoryResult<QString> PreferencesRepository::selectedWallpaper() const
{
    return get(QStringLiteral("appearance.selected_wallpaper"));
}

RepositoryResult<void> PreferencesRepository::setSelectedWallpaper(QString wallpaperId)
{
    if (wallpaperId.trimmed().isEmpty()) return failureVoid(domain::ErrorCategory::Validation);
    return set(QStringLiteral("appearance.selected_wallpaper"), wallpaperId.trimmed());
}

} // namespace something::storage
