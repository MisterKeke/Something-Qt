#include "legacy_import_p.h"

#include "../domain/desktop_application_rules.h"
#include "../domain/favorite_rules.h"
#include "../domain/steam_game.h"
#include "../domain/task_rules.h"
#include "../providers/feature_parsers.h"

#include <QDate>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>

namespace something::services::legacy_import {

QString normalizeLegacyRows(QJsonObject &allRows, QHash<QString, QString> &steamAppIds,
                            QJsonObject &skippedCounts, QJsonArray &warnings)
{
    // Apply the source-to-target column and normalization rules after reading
    // only retained tables. Source IDs remain stable where their target keys permit it.
    QJsonArray tasks = allRows.value(QStringLiteral("tasks")).toArray();
    QJsonArray normalizedTasks;
    QHash<QString, QString> taskDifficulties;
    for (const QJsonValue &value : tasks) {
        QJsonObject task = value.toObject();
        const QString normalizedDifficulty = task.value(QStringLiteral("difficulty")).toString().trimmed().toLower();
        task.insert(QStringLiteral("difficulty"), normalizedDifficulty.isEmpty()
            ? QJsonValue(QJsonValue::Null) : QJsonValue(normalizedDifficulty));
        const QString dueDate = task.value(QStringLiteral("due_date")).toString();
        const QDate date = QDate::fromString(dueDate, Qt::ISODate);
        QString priority = task.value(QStringLiteral("priority")).toString().trimmed().toLower();
        if (priority.isEmpty()) priority = QStringLiteral("medium");
        const QString difficulty = task.value(QStringLiteral("difficulty")).toString();
        if (task.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || task.value(QStringLiteral("title")).toString().trimmed().isEmpty()
            || (!dueDate.isEmpty() && (!date.isValid() || date.toString(Qt::ISODate) != dueDate))
            || !domain::isValidIsoDate(dueDate)
            || (priority != QStringLiteral("low") && priority != QStringLiteral("medium") && priority != QStringLiteral("high"))
            || (!difficulty.isEmpty() && difficulty != QStringLiteral("easy") && difficulty != QStringLiteral("medium") && difficulty != QStringLiteral("hard"))
            || task.value(QStringLiteral("revision")).toString().toLongLong() <= 0) {
            return QStringLiteral("A retained task failed validation.");
        }
        task.insert(QStringLiteral("priority"), priority);
        if (dueDate.isEmpty()) task.insert(QStringLiteral("due_date"), QJsonValue(QJsonValue::Null));
        taskDifficulties.insert(task.value(QStringLiteral("id")).toString(), difficulty);
        normalizedTasks.append(task);
    }
    allRows.insert(QStringLiteral("tasks"), normalizedTasks);

    QJsonArray tags = allRows.value(QStringLiteral("tags")).toArray();
    QJsonArray normalizedTags;
    QSet<QString> tagKeys;
    for (QJsonValue value : tags) {
        QJsonObject tag = value.toObject();
        const QString name = tag.value(QStringLiteral("name")).toString().trimmed();
        if (tag.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || name.isEmpty() || name.toUcs4().size() > 64 || tagKeys.contains(name.toCaseFolded()))
            return QStringLiteral("A task tag is invalid or collides after normalization.");
        tagKeys.insert(name.toCaseFolded());
        tag.insert(QStringLiteral("name"), name);
        tag.insert(QStringLiteral("name_normalized"), name.toCaseFolded());
        normalizedTags.append(tag);
    }
    allRows.insert(QStringLiteral("tags"), normalizedTags);

    QJsonArray categories = allRows.value(QStringLiteral("favorite_categories")).toArray();
    QSet<QString> categoryKeys;
    QHash<QString, QString> categorySources;
    for (qsizetype i = 0; i < categories.size(); ++i) {
        QJsonObject category = categories.at(i).toObject();
        const QString source = category.value(QStringLiteral("source")).toString().toLower();
        const QString name = category.value(QStringLiteral("name")).toString().trimmed();
        bool orderOk = false;
        const int order = category.value(QStringLiteral("display_order")).toString().toInt(&orderOk);
        if (category.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || (source != QStringLiteral("telegram") && source != QStringLiteral("youtube"))
            || name.isEmpty() || name.toUcs4().size() > 80 || !orderOk || order < 0 || order > 1'000'000) {
            return QStringLiteral("A favorite category failed validation.");
        }
        const QString key = source + QLatin1Char(':') + name.toCaseFolded();
        if (categoryKeys.contains(key)) return QStringLiteral("Favorite categories collide after normalization.");
        categoryKeys.insert(key);
        categorySources.insert(category.value(QStringLiteral("id")).toString(), source);
        const QString color = category.value(QStringLiteral("color")).toString();
        const QString normalizedColor = domain::normalizeFavoriteCategoryColor(color);
        if (!color.trimmed().isEmpty() && normalizedColor.isEmpty())
            return QStringLiteral("A favorite category color is invalid.");
        category.insert(QStringLiteral("color"), normalizedColor.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(normalizedColor));
        category.insert(QStringLiteral("source"), source);
        category.insert(QStringLiteral("name"), name);
        category.insert(QStringLiteral("name_normalized"), name.toCaseFolded());
        categories.replace(i, category);
    }
    allRows.insert(QStringLiteral("favorite_categories"), categories);

    QHash<QString, int> tagCounts;
    for (const QJsonValue &value : allRows.value(QStringLiteral("task_tags")).toArray()) {
        const QString taskId = value.toObject().value(QStringLiteral("task_id")).toString();
        if (++tagCounts[taskId] > 32) return QStringLiteral("A task exceeds the retained tag limit.");
    }
    QHash<QString, int> subtaskCounts;
    for (const QJsonValue &value : allRows.value(QStringLiteral("task_subtasks")).toArray()) {
        const QJsonObject row = value.toObject();
        const QString taskId = row.value(QStringLiteral("task_id")).toString();
        bool positionOk = false;
        const int position = row.value(QStringLiteral("position")).toString().toInt(&positionOk);
        if (taskDifficulties.value(taskId) != QStringLiteral("hard")
            || row.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || row.value(QStringLiteral("title")).toString().trimmed().isEmpty()
            || !positionOk || position < 0
            || ++subtaskCounts[taskId] > 100)
            return QStringLiteral("Task subtasks violate the retained hard-task rules.");
    }
    for (const QString &source : {QStringLiteral("telegram"), QStringLiteral("youtube")}) {
        const QString table = source + QStringLiteral("_favorites");
        QJsonArray favorites = allRows.value(table).toArray();
        QSet<QString> identities;
        for (qsizetype i = 0; i < favorites.size(); ++i) {
            QJsonObject row = favorites.at(i).toObject();
            const QString identityColumn = source == QStringLiteral("telegram")
                ? QStringLiteral("username") : QStringLiteral("channel_id");
            QString identity = row.value(identityColumn).toString();
            bool channelId = false;
            identity = source == QStringLiteral("telegram") ? domain::normalizeTelegramChannel(identity)
                : domain::normalizeYouTubeReference(identity, &channelId);
            if (identity.isEmpty() || (source == QStringLiteral("youtube") && !channelId)
                || identities.contains(identity)) return QStringLiteral("A source favorite has an invalid or duplicate identity.");
            identities.insert(identity);
            const QJsonValue category = row.value(QStringLiteral("category_id"));
            if (!category.isNull() && categorySources.value(category.toString()) != source)
                return QStringLiteral("A favorite references a category for another source.");
            row.insert(identityColumn, identity);
            favorites.replace(i, row);
        }
        allRows.insert(table, favorites);
    }
    for (const QString &table : {QStringLiteral("favorite_update_checkpoints"),
                                  QStringLiteral("favorite_update_seen_items"), QStringLiteral("favorite_news_items")}) {
        QJsonArray providerRows = allRows.value(table).toArray();
        for (qsizetype i = 0; i < providerRows.size(); ++i) {
            QJsonObject row = providerRows.at(i).toObject();
            const QString source = row.value(QStringLiteral("source")).toString();
            if (domain::normalizeFavoriteSource(source).isEmpty())
                return QStringLiteral("Provider state has an unsupported source.");
            if (source == QStringLiteral("telegram")) {
                const QString identity = domain::normalizeTelegramChannel(row.value(QStringLiteral("source_id")).toString());
                if (identity.isEmpty()) return QStringLiteral("Provider state has an invalid Telegram identity.");
                row.insert(QStringLiteral("source_id"), identity);
            }
            if (table == QStringLiteral("favorite_news_items")) {
                QJsonParseError error;
                const QJsonDocument payload = QJsonDocument::fromJson(row.value(QStringLiteral("payload_json")).toString().toUtf8(), &error);
                if (error.error != QJsonParseError::NoError || !payload.isObject())
                    return QStringLiteral("A stored favorite-news payload is malformed.");
                const QJsonObject fields = payload.object();
                const QUrl link = source == QStringLiteral("telegram")
                    ? domain::telegramPostUrl(row.value(QStringLiteral("source_id")).toString(), fields.value(QStringLiteral("postId")).toString())
                    : domain::youTubeVideoUrl(fields.value(QStringLiteral("videoId")).toString());
                if (link.isEmpty()) return QStringLiteral("A favorite-news payload is missing its stable post/video identity.");
            }
            providerRows.replace(i, row);
        }
        allRows.insert(table, providerRows);
    }
    QJsonArray locations = allRows.value(QStringLiteral("saved_weather")).toArray();
    for (qsizetype i = 0; i < locations.size(); ++i) {
        QJsonObject row = locations.at(i).toObject();
        bool latitudeOk = false, longitudeOk = false;
        const double latitude = row.value(QStringLiteral("latitude")).toString().toDouble(&latitudeOk);
        const double longitude = row.value(QStringLiteral("longitude")).toString().toDouble(&longitudeOk);
        if (!latitudeOk || !longitudeOk || !domain::isValidWeatherCoordinates(latitude, longitude))
            return QStringLiteral("The saved weather location has invalid coordinates.");
        const QString forecast = row.value(QStringLiteral("forecast_json")).toString();
        if (!forecast.isEmpty() && !providers::parseWeatherForecast(forecast.toUtf8()).succeeded()) {
            row.insert(QStringLiteral("forecast_json"), QJsonValue(QJsonValue::Null));
            row.insert(QStringLiteral("forecast_updated_at"), QJsonValue(QJsonValue::Null));
            skippedCounts.insert(QStringLiteral("weather_forecast_cache"), 1);
            warnings.append(QStringLiteral("The saved location was retained; its malformed forecast cache was skipped."));
        }
        locations.replace(i, row);
    }
    allRows.insert(QStringLiteral("saved_weather"), locations);

    for (const QJsonValue &value : allRows.value(QStringLiteral("favorite_news_state")).toArray()) {
        QJsonParseError error;
        const QJsonDocument errors = QJsonDocument::fromJson(value.toObject().value(QStringLiteral("errors_json")).toString().toUtf8(), &error);
        if (error.error != QJsonParseError::NoError || !errors.isArray())
            return QStringLiteral("The favorite-news scan state is malformed.");
    }
    QSet<QString> setupNames;
    for (const QJsonValue &value : allRows.value(QStringLiteral("setups")).toArray()) {
        const QJsonObject row = value.toObject();
        const QString name = row.value(QStringLiteral("name")).toString().trimmed();
        if (row.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || name.isEmpty() || name.toUcs4().size() > 120
            || row.value(QStringLiteral("description")).toString().toUcs4().size() > 300
            || setupNames.contains(name.toCaseFolded()))
            return QStringLiteral("A Setup name, description, or identity is invalid or collides after normalization.");
        setupNames.insert(name.toCaseFolded());
    }
    for (const QJsonValue &value : allRows.value(QStringLiteral("setup_apps")).toArray()) {
        bool ok = false;
        const int position = value.toObject().value(QStringLiteral("position")).toString().toInt(&ok);
        if (!ok || position < 0) return QStringLiteral("A Setup membership has an invalid position.");
    }

    for (const QJsonValue &value : allRows.value(QStringLiteral("desktop_apps")).toArray()) {
        const QJsonObject row = value.toObject();
        const QString path = row.value(QStringLiteral("executable_path")).toString();
        const QFileInfo executable(path);
        static const QRegularExpression windowsAbsolute(QStringLiteral("^(?:[A-Za-z]:[\\\\/]|\\\\\\\\)"));
        if (row.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || !domain::normalizeDesktopApplicationName(row.value(QStringLiteral("display_name")).toString())
            || (!executable.isAbsolute() && !windowsAbsolute.match(path).hasMatch())
            || executable.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0
            || path.contains(QChar::Null) || path.contains(QLatin1Char('\n')))
            return QStringLiteral("A saved application has an invalid display name or executable path.");
        if (!executable.exists()) warnings.append(QStringLiteral("Saved application %1 is currently unavailable; its record and Setup membership were retained.")
            .arg(row.value(QStringLiteral("id")).toString()));
    }
    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    QJsonArray games = allRows.value(QStringLiteral("steam_games")).toArray();
    for (qsizetype i = 0; i < games.size(); ++i) {
        QJsonObject game = games.at(i).toObject();
        const auto store = domain::normalizeSteamStoreUrl(game.value(QStringLiteral("store_url")).toString());
        const QString artwork = game.value(QStringLiteral("image_source_url")).toString();
        const QString status = game.value(QStringLiteral("price_status")).toString();
        const QString currency = game.value(QStringLiteral("currency")).toString();
        const QString country = game.value(QStringLiteral("price_country_code")).toString();
        const QString name = game.value(QStringLiteral("name")).toString();
        bool discountOk = false;
        const int discount = game.value(QStringLiteral("discount_percent")).toString().toInt(&discountOk);
        auto validMinor = [&](const QString &key) {
            if (game.value(key).isNull()) return true;
            bool ok = false;
            const qint64 amount = game.value(key).toString().toLongLong(&ok);
            return ok && amount >= 0;
        };
        if (game.value(QStringLiteral("id")).toString().toLongLong() <= 0
            || !store.isValid() || QString::number(store.appId) != game.value(QStringLiteral("steam_app_id")).toString()
            || name.trimmed().isEmpty() || name.toUcs4().size() > 300
            || (!artwork.isEmpty() && domain::normalizeSteamArtworkUrl(artwork).isEmpty())
            || !countryPattern.match(country).hasMatch()
            || !discountOk || discount < 0 || discount > 100
            || (!currency.isEmpty() && !currencyPattern.match(currency).hasMatch())
            || !validMinor(QStringLiteral("regular_price_minor")) || !validMinor(QStringLiteral("current_price_minor"))
            || (status != QStringLiteral("priced") && status != QStringLiteral("free") && status != QStringLiteral("unavailable"))
            || (status == QStringLiteral("priced") && (currency.isEmpty()
                || game.value(QStringLiteral("regular_price_minor")).isNull()
                || game.value(QStringLiteral("current_price_minor")).isNull())))
            return QStringLiteral("A Steam record has invalid identity, price, currency, country, or artwork fields.");
        game.insert(QStringLiteral("store_url"), store.canonicalUrl);
        steamAppIds.insert(game.value(QStringLiteral("id")).toString(), QString::number(store.appId));
        games.replace(i, game);
    }
    allRows.insert(QStringLiteral("steam_games"), games);
    const QJsonArray settings = allRows.value(QStringLiteral("steam_game_settings")).toArray();
    if (settings.size() != 1 || settings.first().toObject().value(QStringLiteral("id")).toString() != QStringLiteral("1")
        || !domain::isSupportedSteamCountry(settings.first().toObject().value(QStringLiteral("country_code")).toString()))
        return QStringLiteral("Steam settings contain an unsupported country.");
    return {};
}

void normalizeLegacyPreferences(QJsonObject &allRows, QJsonObject &skippedCounts,
                                QJsonArray &warnings)
{
    // Source favorite currencies are case-sensitive while the target stores canonical pairs.
    QJsonArray currencies;
    QSet<QString> currencyPairs;
    for (const QJsonValue &value : allRows.value(QStringLiteral("currency_favorites")).toArray()) {
        QJsonObject row = value.toObject();
        const QString base = row.value(QStringLiteral("base_code")).toString().trimmed().toUpper();
        const QString quote = row.value(QStringLiteral("quote_code")).toString().trimmed().toUpper();
        static const QRegularExpression code(QStringLiteral("^[A-Z]{3}$"));
        const QString pair = base + QLatin1Char('/') + quote;
        if (!code.match(base).hasMatch() || !code.match(quote).hasMatch() || currencyPairs.contains(pair)) {
            skippedCounts.insert(QStringLiteral("currency_favorites"), skippedCounts.value(QStringLiteral("currency_favorites")).toInt() + 1);
            continue;
        }
        currencyPairs.insert(pair);
        row.insert(QStringLiteral("base_code"), base);
        row.insert(QStringLiteral("quote_code"), quote);
        currencies.append(row);
    }
    allRows.insert(QStringLiteral("currency_favorites"), currencies);

    const QSet<QString> builtinSelections{QStringLiteral("builtin:original"), QStringLiteral("builtin:sandrone"),
                                        QStringLiteral("builtin:hu-tao"), QStringLiteral("builtin:skirk")};
    QSet<QString> wallpaperSelections;
    for (const QJsonValue &value : allRows.value(QStringLiteral("wallpapers")).toArray())
        wallpaperSelections.insert(QStringLiteral("custom:") + value.toObject().value(QStringLiteral("id")).toString());
    QJsonArray preferences;
    for (const QJsonValue &value : allRows.value(QStringLiteral("preferences")).toArray()) {
        QJsonObject preference = value.toObject();
        const QString key = preference.value(QStringLiteral("key")).toString();
        QString stored = preference.value(QStringLiteral("value")).toString();
        if (key == QStringLiteral("appearance.selected_wallpaper")
            && !builtinSelections.contains(stored) && !wallpaperSelections.contains(stored)) {
            skippedCounts.insert(QStringLiteral("selected_wallpaper"), 1);
            warnings.append(QStringLiteral("The selected wallpaper was unavailable; Qt will use its default selection."));
            continue;
        }
        if (key == QStringLiteral("tasks.week_start")) {
            bool ok = false;
            const int weekday = stored.toInt(&ok);
            if (!ok || weekday < 0 || weekday > 6) {
                stored = QStringLiteral("1");
                warnings.append(QStringLiteral("An invalid week-start preference used the reference Monday default."));
            }
            preference.insert(QStringLiteral("value"), stored);
        }
        preferences.append(preference);
    }
    allRows.insert(QStringLiteral("preferences"), preferences);
}

} // namespace something::services::legacy_import
