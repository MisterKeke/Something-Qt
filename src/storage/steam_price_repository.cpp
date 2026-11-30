#include "steam_price_repository.h"
#include "repository_sql_helpers_p.h"
#include "repository_asset_helpers_p.h"
#include "steam_catalog_repository_helpers_p.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QSet>
#include <QSqlDriver>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace something::storage {

using repository_detail::Transaction;
using repository_detail::bindAsset;
using repository_detail::failure;
using repository_detail::failureVoid;
using repository_detail::nullableString;
using repository_detail::queryFailure;
using repository_detail::setSteamCatalogArtwork;
using repository_detail::sqlText;
using repository_detail::upsertSteamCatalogDetails;
using repository_detail::validAsset;

namespace {

std::optional<qint64> nullableInteger(const QVariant &value)
{
    return value.isNull() ? std::nullopt : std::optional<qint64>(value.toLongLong());
}

RepositoryResult<void> recordSteamPriceObservation(QSqlDatabase &database,
                                                   const SteamGame &game,
                                                   const QString &observedAtUtc)
{
    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    const bool priced = game.priceStatus == QStringLiteral("priced");
    const bool free = game.priceStatus == QStringLiteral("free");
    const bool unavailable = game.priceStatus == QStringLiteral("unavailable");
    const bool unsupported = game.priceStatus == QStringLiteral("unsupported");
    if (game.id <= 0 || game.steamAppId <= 0
        || !countryPattern.match(game.priceCountryCode).hasMatch()
        || (!game.currency.isEmpty() && !currencyPattern.match(game.currency).hasMatch())
        || game.discountPercent < 0 || game.discountPercent > 100
        || (!priced && game.discountPercent != 0)
        || (priced && (game.currency.isEmpty() || !game.currentPriceMinor
                       || !game.regularPriceMinor))
        || (free && (game.currentPriceMinor != std::optional<qint64>(0)
                     || game.regularPriceMinor != std::optional<qint64>(0)))
        || ((unavailable || unsupported)
            && (game.currentPriceMinor || game.regularPriceMinor))) {
        return failureVoid(domain::ErrorCategory::Validation);
    }

    // Keep unavailable and unsupported checks as state-only observations; no price is inferred.
    QDateTime timestamp = QDateTime::fromString(observedAtUtc, Qt::ISODateWithMs);
    if (!timestamp.isValid()) timestamp = QDateTime::fromString(observedAtUtc, Qt::ISODate);
    if (!timestamp.isValid()) return failureVoid(domain::ErrorCategory::Validation);
    timestamp = timestamp.toUTC();
    const QString normalizedTimestamp = timestamp.toString(Qt::ISODateWithMs);
    const QString observationDay = timestamp.date().toString(Qt::ISODate);

    QSqlQuery previous(database);
    previous.prepare(QStringLiteral(
        "SELECT price_state,current_price_minor,regular_price_minor,discount_percent,"
        "date(observed_at_utc) FROM steam_price_observations "
        "WHERE steam_game_id=? AND country_code=? AND currency_code IS ? "
        "ORDER BY observed_at_utc DESC,id DESC LIMIT 1"));
    previous.addBindValue(game.id);
    previous.addBindValue(game.priceCountryCode);
    previous.addBindValue(nullableString(game.currency));
    if (!previous.exec()) return failureVoid(queryFailure(previous));

    bool unchangedToday = false;
    if (previous.next()) {
        unchangedToday = previous.value(0).toString() == game.priceStatus
            && nullableInteger(previous.value(1)) == game.currentPriceMinor
            && nullableInteger(previous.value(2)) == game.regularPriceMinor
            && previous.value(3).toInt() == game.discountPercent
            && previous.value(4).toString() == observationDay;
    }
    previous.finish();
    if (unchangedToday) return {};

    QSqlQuery insert(database);
    insert.prepare(QStringLiteral(
        "INSERT INTO steam_price_observations(steam_game_id,steam_app_id,country_code,"
        "currency_code,price_state,current_price_minor,regular_price_minor,"
        "discount_percent,observed_at_utc) VALUES(?,?,?,?,?,?,?,?,?)"));
    insert.addBindValue(game.id);
    insert.addBindValue(game.steamAppId);
    insert.addBindValue(game.priceCountryCode);
    insert.addBindValue(nullableString(game.currency));
    insert.addBindValue(game.priceStatus);
    insert.addBindValue(game.currentPriceMinor
        ? QVariant(*game.currentPriceMinor) : QVariant());
    insert.addBindValue(game.regularPriceMinor
        ? QVariant(*game.regularPriceMinor) : QVariant());
    insert.addBindValue(game.discountPercent);
    insert.addBindValue(normalizedTimestamp);
    if (!insert.exec()) return failureVoid(queryFailure(insert));
    return {};
}

} // namespace

SteamRepository::SteamRepository(QSqlDatabase &database) : m_database(database) {}

RepositoryResult<SteamSettings> SteamRepository::settings() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT country_code FROM steam_game_settings WHERE id=1")) || !query.next())
        return failure<SteamSettings>(queryFailure(query));
    RepositoryResult<SteamSettings> result;
    result.value.countryCode = query.value(0).toString();
    return result;
}

RepositoryResult<void> SteamRepository::setCountry(QString countryCode)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    countryCode = countryCode.trimmed().toUpper();
    static const QRegularExpression code(QStringLiteral("^[A-Z]{2}$"));
    if (!code.match(countryCode).hasMatch()) return failureVoid(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE steam_game_settings SET country_code=?,updated_at=CURRENT_TIMESTAMP WHERE id=1"));
    query.addBindValue(countryCode);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
                                        : failureVoid(domain::ErrorCategory::Storage);
}

RepositoryResult<QVector<SteamGame>> SteamRepository::list() const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    if (!query.exec(QStringLiteral("SELECT id FROM steam_games ORDER BY name COLLATE NOCASE,id")))
        return failure<QVector<SteamGame>>(queryFailure(query));
    QVector<qint64> ids;
    while (query.next()) ids.push_back(query.value(0).toLongLong());
    query.finish();
    RepositoryResult<QVector<SteamGame>> result;
    for (qint64 id : ids) {
        auto item = load(id);
        if (!item.succeeded()) return failure<QVector<SteamGame>>(item.error.category());
        result.value.push_back(item.value);
    }
    return result;
}

RepositoryResult<SteamGame> SteamRepository::get(qint64 id) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    return load(id);
}

RepositoryResult<SteamGame> SteamRepository::load(qint64 id) const
{
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT id,steam_app_id,store_url,name,image_source_url,price_status,currency,regular_price_minor,current_price_minor,discount_percent,price_country_code,last_checked_at,last_attempted_at,last_refresh_error,created_at,updated_at FROM steam_games WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failure<SteamGame>(queryFailure(query));
    if (!query.next()) return failure<SteamGame>(domain::ErrorCategory::NotFound);
    SteamGame game;
    game.id = query.value(0).toLongLong();
    game.steamAppId = query.value(1).toLongLong();
    game.storeUrl = query.value(2).toString();
    game.name = query.value(3).toString();
    game.imageSourceUrl = query.value(4).toString();
    game.priceStatus = query.value(5).toString();
    game.currency = query.value(6).toString();
    if (!query.value(7).isNull()) game.regularPriceMinor = query.value(7).toLongLong();
    if (!query.value(8).isNull()) game.currentPriceMinor = query.value(8).toLongLong();
    game.discountPercent = query.value(9).toInt();
    game.priceCountryCode = query.value(10).toString();
    game.lastCheckedAt = query.value(11).toString();
    game.lastAttemptedAt = query.value(12).toString();
    game.lastRefreshError = query.value(13).toString();
    game.createdAt = query.value(14).toString();
    game.updatedAt = query.value(15).toString();
    query.finish();
    QSqlQuery artwork(m_database);
    artwork.prepare(QStringLiteral("SELECT filename,mime_type,byte_size FROM steam_game_images WHERE game_id=?"));
    artwork.addBindValue(id);
    if (!artwork.exec()) return failure<SteamGame>(queryFailure(artwork));
    if (artwork.next()) game.artwork = AssetMetadata{artwork.value(0).toString(), artwork.value(1).toString(), artwork.value(2).toLongLong()};
    RepositoryResult<SteamGame> result;
    result.value = std::move(game);
    return result;
}

RepositoryResult<SteamGame> SteamRepository::add(
    SteamGame game, const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    game.name = game.name.trimmed();
    game.priceStatus = game.priceStatus.trimmed().toLower();
    game.currency = game.currency.trimmed().toUpper();
    game.priceCountryCode = game.priceCountryCode.trimmed().toUpper();
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    if (game.steamAppId <= 0 || game.steamAppId > 4294967295LL
        || game.storeUrl.trimmed().isEmpty() || game.name.isEmpty()
        || game.name.toUcs4().size() > 300
        || game.priceCountryCode.isEmpty() || !countryPattern.match(game.priceCountryCode).hasMatch()
        || (game.priceStatus != QStringLiteral("priced")
            && game.priceStatus != QStringLiteral("free")
            && game.priceStatus != QStringLiteral("unavailable")
            && game.priceStatus != QStringLiteral("unsupported"))
        || (!game.currency.isEmpty() && !currencyPattern.match(game.currency).hasMatch())
        || game.discountPercent < 0 || game.discountPercent > 100
        || (game.regularPriceMinor && *game.regularPriceMinor < 0)
        || (game.currentPriceMinor && *game.currentPriceMinor < 0))
        return failure<SteamGame>(domain::ErrorCategory::Validation);
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGame>(domain::ErrorCategory::Cancelled);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<SteamGame>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO steam_games(steam_app_id,store_url,name,image_source_url,price_status,currency,regular_price_minor,current_price_minor,discount_percent,price_country_code,last_checked_at,last_attempted_at,last_refresh_error) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?)"));
    query.addBindValue(game.steamAppId);
    query.addBindValue(game.storeUrl);
    query.addBindValue(game.name);
    query.addBindValue(sqlText(game.imageSourceUrl));
    query.addBindValue(game.priceStatus);
    query.addBindValue(nullableString(game.currency));
    query.addBindValue(game.regularPriceMinor ? QVariant(*game.regularPriceMinor) : QVariant());
    query.addBindValue(game.currentPriceMinor ? QVariant(*game.currentPriceMinor) : QVariant());
    query.addBindValue(game.discountPercent);
    query.addBindValue(game.priceCountryCode);
    query.addBindValue(nullableString(game.lastCheckedAt));
    query.addBindValue(nullableString(game.lastAttemptedAt));
    query.addBindValue(sqlText(game.lastRefreshError));
    if (!query.exec()) return failure<SteamGame>(queryFailure(query));
    game.id = query.lastInsertId().toLongLong();
    query.finish();
    const auto catalog = upsertSteamCatalogDetails(m_database, {
        quint32(game.steamAppId), game.storeUrl, game.name, game.imageSourceUrl});
    if (!catalog.succeeded()) return failure<SteamGame>(catalog.error.category());
    const auto observation = recordSteamPriceObservation(m_database, game, game.lastCheckedAt);
    if (!observation.succeeded())
        return failure<SteamGame>(observation.error.category());
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGame>(domain::ErrorCategory::Cancelled);
    const auto inserted = load(game.id);
    if (!inserted.succeeded()) return inserted;
    if (!transaction.commit()) return failure<SteamGame>(domain::ErrorCategory::Storage);
    return inserted;
}

RepositoryResult<SteamGame> SteamRepository::updateRefresh(
    SteamGame game, const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (game.id <= 0) return failure<SteamGame>(domain::ErrorCategory::Validation);
    game.name = game.name.trimmed();
    game.priceStatus = game.priceStatus.trimmed().toLower();
    game.currency = game.currency.trimmed().toUpper();
    game.priceCountryCode = game.priceCountryCode.trimmed().toUpper();
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    if (game.steamAppId <= 0 || game.steamAppId > 4294967295LL
        || game.storeUrl.trimmed().isEmpty() || game.name.isEmpty()
        || game.name.toUcs4().size() > 300 || !countryPattern.match(game.priceCountryCode).hasMatch()
        || (game.priceStatus != QStringLiteral("priced")
            && game.priceStatus != QStringLiteral("free")
            && game.priceStatus != QStringLiteral("unavailable")
            && game.priceStatus != QStringLiteral("unsupported"))
        || (!game.currency.isEmpty() && !currencyPattern.match(game.currency).hasMatch())
        || game.discountPercent < 0 || game.discountPercent > 100
        || (game.regularPriceMinor && *game.regularPriceMinor < 0)
        || (game.currentPriceMinor && *game.currentPriceMinor < 0))
        return failure<SteamGame>(domain::ErrorCategory::Validation);
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGame>(domain::ErrorCategory::Cancelled);
    Transaction transaction(m_database);
    if (!transaction.active()) return failure<SteamGame>(domain::ErrorCategory::Storage);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("UPDATE steam_games SET store_url=?,name=?,image_source_url=?,price_status=?,currency=?,regular_price_minor=?,current_price_minor=?,discount_percent=?,price_country_code=?,last_checked_at=?,last_attempted_at=?,last_refresh_error=?,updated_at=CURRENT_TIMESTAMP WHERE id=?"));
    query.addBindValue(game.storeUrl);
    query.addBindValue(game.name);
    query.addBindValue(sqlText(game.imageSourceUrl));
    query.addBindValue(game.priceStatus);
    query.addBindValue(nullableString(game.currency));
    query.addBindValue(game.regularPriceMinor ? QVariant(*game.regularPriceMinor) : QVariant());
    query.addBindValue(game.currentPriceMinor ? QVariant(*game.currentPriceMinor) : QVariant());
    query.addBindValue(game.discountPercent);
    query.addBindValue(game.priceCountryCode);
    query.addBindValue(nullableString(game.lastCheckedAt));
    query.addBindValue(nullableString(game.lastAttemptedAt));
    query.addBindValue(sqlText(game.lastRefreshError));
    query.addBindValue(game.id);
    if (!query.exec()) return failure<SteamGame>(queryFailure(query));
    if (query.numRowsAffected() != 1) return failure<SteamGame>(domain::ErrorCategory::NotFound);
    query.finish();
    const auto catalog = upsertSteamCatalogDetails(m_database, {
        quint32(game.steamAppId), game.storeUrl, game.name, game.imageSourceUrl});
    if (!catalog.succeeded()) return failure<SteamGame>(catalog.error.category());
    const auto observation = recordSteamPriceObservation(m_database, game, game.lastCheckedAt);
    if (!observation.succeeded())
        return failure<SteamGame>(observation.error.category());
    if (cancellationRequested && cancellationRequested())
        return failure<SteamGame>(domain::ErrorCategory::Cancelled);
    const auto updated = load(game.id);
    if (!updated.succeeded()) return updated;
    if (!transaction.commit()) return failure<SteamGame>(domain::ErrorCategory::Storage);
    return updated;
}

RepositoryResult<void> SteamRepository::applyRefreshBatch(
    const QVector<SteamRefreshUpdate> &updates,
    const std::function<bool()> &cancellationRequested)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);

    QSqlQuery failedUpdate(m_database);
    failedUpdate.prepare(QStringLiteral(
        "UPDATE steam_games SET last_attempted_at=?,last_refresh_error=?,updated_at=? WHERE id=?"));
    QSqlQuery successfulUpdate(m_database);
    successfulUpdate.prepare(QStringLiteral(
        "UPDATE steam_games SET name=?,image_source_url=?,price_status=?,currency=?,"
        "regular_price_minor=?,current_price_minor=?,discount_percent=?,price_country_code=?,"
        "last_checked_at=?,last_attempted_at=?,last_refresh_error='',updated_at=? WHERE id=?"));

    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    QSet<qint64> updatedIds;
    for (const SteamRefreshUpdate &update : updates) {
        if (cancellationRequested && cancellationRequested())
            return failureVoid(domain::ErrorCategory::Cancelled);
        if (update.gameId <= 0 || update.attemptedAt.isEmpty()
            || updatedIds.contains(update.gameId))
            return failureVoid(domain::ErrorCategory::Validation);
        updatedIds.insert(update.gameId);

        if (!update.refreshedGame) {
            QString safeError = update.safeError.trimmed();
            if (safeError.isEmpty()) safeError = QStringLiteral("Price could not be refreshed.");
            const auto points = safeError.toUcs4();
            if (points.size() > 1000)
                safeError = QString::fromStdU32String(std::u32string(points.cbegin(), points.cbegin() + 1000));
            failedUpdate.bindValue(0, update.attemptedAt);
            failedUpdate.bindValue(1, safeError);
            failedUpdate.bindValue(2, update.attemptedAt);
            failedUpdate.bindValue(3, update.gameId);
            if (!failedUpdate.exec()) return failureVoid(queryFailure(failedUpdate));
            if (failedUpdate.numRowsAffected() != 1)
                return failureVoid(domain::ErrorCategory::NotFound);
            failedUpdate.finish();
            continue;
        }

        const SteamGame &game = *update.refreshedGame;
        const bool knownStatus = game.priceStatus == QStringLiteral("priced")
            || game.priceStatus == QStringLiteral("free")
            || game.priceStatus == QStringLiteral("unavailable")
            || game.priceStatus == QStringLiteral("unsupported");
        if (game.id != update.gameId || game.steamAppId <= 0
            || game.steamAppId > 4294967295LL || game.name.trimmed().isEmpty()
            || game.name.toUcs4().size() > 300 || !knownStatus
            || !countryPattern.match(game.priceCountryCode).hasMatch()
            || (!game.currency.isEmpty() && !currencyPattern.match(game.currency).hasMatch())
            || game.discountPercent < 0 || game.discountPercent > 100
            || (game.regularPriceMinor && *game.regularPriceMinor < 0)
            || (game.currentPriceMinor && *game.currentPriceMinor < 0)
            || (game.priceStatus == QStringLiteral("priced")
                && (game.currency.isEmpty() || !game.currentPriceMinor
                    || !game.regularPriceMinor)))
            return failureVoid(domain::ErrorCategory::Validation);

        successfulUpdate.bindValue(0, game.name.trimmed());
        successfulUpdate.bindValue(1, game.imageSourceUrl);
        successfulUpdate.bindValue(2, game.priceStatus);
        successfulUpdate.bindValue(3, nullableString(game.currency));
        successfulUpdate.bindValue(4, game.regularPriceMinor
            ? QVariant(*game.regularPriceMinor) : QVariant());
        successfulUpdate.bindValue(5, game.currentPriceMinor
            ? QVariant(*game.currentPriceMinor) : QVariant());
        successfulUpdate.bindValue(6, game.discountPercent);
        successfulUpdate.bindValue(7, game.priceCountryCode);
        successfulUpdate.bindValue(8, update.attemptedAt);
        successfulUpdate.bindValue(9, update.attemptedAt);
        successfulUpdate.bindValue(10, update.attemptedAt);
        successfulUpdate.bindValue(11, update.gameId);
        if (!successfulUpdate.exec()) return failureVoid(queryFailure(successfulUpdate));
        if (successfulUpdate.numRowsAffected() != 1)
            return failureVoid(domain::ErrorCategory::NotFound);
        successfulUpdate.finish();
        const auto catalog = upsertSteamCatalogDetails(m_database, {
            quint32(game.steamAppId), game.storeUrl, game.name, game.imageSourceUrl});
        if (!catalog.succeeded()) return failureVoid(catalog.error.category());
        const auto observation = recordSteamPriceObservation(
            m_database, game, update.attemptedAt);
        if (!observation.succeeded())
            return failureVoid(observation.error.category());
    }

    if (cancellationRequested && cancellationRequested())
        return failureVoid(domain::ErrorCategory::Cancelled);
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<void> SteamRepository::setArtwork(qint64 gameId, const AssetMetadata &asset)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (gameId <= 0 || !validAsset(asset, {QStringLiteral("image/jpeg"), QStringLiteral("image/png"), QStringLiteral("image/webp")}))
        return failureVoid(domain::ErrorCategory::Validation);
    Transaction transaction(m_database);
    if (!transaction.active()) return failureVoid(domain::ErrorCategory::Storage);
    QSqlQuery gameQuery(m_database);
    gameQuery.prepare(QStringLiteral(
        "SELECT steam_app_id,store_url,name,image_source_url FROM steam_games WHERE id=?"));
    gameQuery.addBindValue(gameId);
    if (!gameQuery.exec()) return failureVoid(queryFailure(gameQuery));
    if (!gameQuery.next()) return failureVoid(domain::ErrorCategory::NotFound);
    const qint64 storedAppId = gameQuery.value(0).toLongLong();
    if (storedAppId <= 0 || storedAppId > 4294967295LL)
        return failureVoid(domain::ErrorCategory::Storage);
    const quint32 appId = quint32(storedAppId);
    const QString storeUrl = gameQuery.value(1).toString();
    const QString name = gameQuery.value(2).toString();
    const QString sourceUrl = gameQuery.value(3).toString();
    gameQuery.finish();
    if (sourceUrl.isEmpty()) return failureVoid(domain::ErrorCategory::Conflict);
    const auto catalog = upsertSteamCatalogDetails(m_database, {
        appId, storeUrl, name, sourceUrl});
    if (!catalog.succeeded()) return failureVoid(catalog.error.category());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("INSERT INTO steam_game_images(game_id,filename,mime_type,byte_size) VALUES(?,?,?,?) ON CONFLICT(game_id) DO UPDATE SET filename=excluded.filename,mime_type=excluded.mime_type,byte_size=excluded.byte_size,updated_at=CURRENT_TIMESTAMP"));
    query.addBindValue(gameId);
    bindAsset(query, 1, asset);
    if (!query.exec()) return failureVoid(queryFailure(query));
    query.finish();
    const auto sharedArtwork = setSteamCatalogArtwork(m_database, appId, sourceUrl,
        {sourceUrl, asset.filename, asset.mimeType, asset.byteSize});
    if (!sharedArtwork.succeeded()) return failureVoid(sharedArtwork.error.category());
    if (!transaction.commit()) return failureVoid(domain::ErrorCategory::Storage);
    return {};
}

RepositoryResult<void> SteamRepository::removeArtwork(qint64 gameId)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM steam_game_images WHERE game_id=?"));
    query.addBindValue(gameId);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return {};
}

RepositoryResult<void> SteamRepository::remove(qint64 id)
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("DELETE FROM steam_games WHERE id=?"));
    query.addBindValue(id);
    if (!query.exec()) return failureVoid(queryFailure(query));
    return query.numRowsAffected() == 1 ? RepositoryResult<void>{}
                                        : failureVoid(domain::ErrorCategory::NotFound);
}

RepositoryResult<bool> SteamRepository::hasArtworkFilename(const QString &filename) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (filename.isEmpty()) return failure<bool>(domain::ErrorCategory::Validation);
    QSqlQuery query(m_database);
    query.prepare(QStringLiteral("SELECT 1 FROM steam_game_images WHERE filename=? LIMIT 1"));
    query.addBindValue(filename);
    if (!query.exec()) return failure<bool>(queryFailure(query));
    RepositoryResult<bool> result;
    result.value = query.next();
    return result;
}

RepositoryResult<QVector<SteamPriceHistoryMarket>> SteamRepository::priceHistoryMarkets(
    qint64 gameId, const std::function<bool()> &cancellationRequested) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (cancellationRequested && cancellationRequested())
        return failure<QVector<SteamPriceHistoryMarket>>(domain::ErrorCategory::Cancelled);
    if (gameId <= 0)
        return failure<QVector<SteamPriceHistoryMarket>>(domain::ErrorCategory::Validation);

    QSqlQuery query(m_database);
    query.setForwardOnly(true);
    query.prepare(QStringLiteral(
        "SELECT country_code,currency_code,COUNT(*),MIN(observed_at_utc),"
        "MAX(observed_at_utc) FROM steam_price_observations WHERE steam_game_id=? "
        "GROUP BY country_code,currency_code "
        "ORDER BY MAX(observed_at_utc) DESC,country_code ASC,currency_code ASC"));
    query.addBindValue(gameId);
    if (!query.exec())
        return failure<QVector<SteamPriceHistoryMarket>>(queryFailure(query));

    RepositoryResult<QVector<SteamPriceHistoryMarket>> result;
    while (query.next()) {
        if (cancellationRequested && cancellationRequested())
            return failure<QVector<SteamPriceHistoryMarket>>(domain::ErrorCategory::Cancelled);
        SteamPriceHistoryMarket market;
        market.countryCode = query.value(0).toString();
        market.currencyCode = query.value(1).toString();
        market.observationCount = query.value(2).toLongLong();
        market.firstObservationAtUtc = query.value(3).toString();
        market.mostRecentObservationAtUtc = query.value(4).toString();
        result.value.push_back(std::move(market));
    }
    if (query.lastError().isValid())
        return failure<QVector<SteamPriceHistoryMarket>>(queryFailure(query));
    return result;
}

RepositoryResult<SteamPriceHistorySnapshot> SteamRepository::priceHistory(
    qint64 gameId, QString countryCode, QString currencyCode,
    SteamPriceHistoryRange range,
    const std::function<bool()> &cancellationRequested) const
{
    Q_ASSERT(QThread::currentThread() == m_database.driver()->thread());
    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);
    countryCode = countryCode.trimmed().toUpper();
    currencyCode = currencyCode.trimmed().toUpper();
    static const QRegularExpression countryPattern(QStringLiteral("^[A-Z]{2}$"));
    static const QRegularExpression currencyPattern(QStringLiteral("^[A-Z]{3}$"));
    if (gameId <= 0 || !countryPattern.match(countryCode).hasMatch()
        || (!currencyCode.isEmpty() && !currencyPattern.match(currencyCode).hasMatch())) {
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Validation);
    }

    QString intervalStartUtc;
    const QDateTime nowUtc = QDateTime::currentDateTimeUtc();
    switch (range) {
    case SteamPriceHistoryRange::Days7:
        intervalStartUtc = nowUtc.addDays(-7).toString(Qt::ISODateWithMs);
        break;
    case SteamPriceHistoryRange::Days30:
        intervalStartUtc = nowUtc.addDays(-30).toString(Qt::ISODateWithMs);
        break;
    case SteamPriceHistoryRange::Days90:
        intervalStartUtc = nowUtc.addDays(-90).toString(Qt::ISODateWithMs);
        break;
    case SteamPriceHistoryRange::Year1:
        intervalStartUtc = nowUtc.addYears(-1).toString(Qt::ISODateWithMs);
        break;
    case SteamPriceHistoryRange::All:
        break;
    default:
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Validation);
    }

    QSqlQuery exists(m_database);
    exists.setForwardOnly(true);
    exists.prepare(QStringLiteral("SELECT 1 FROM steam_games WHERE id=?"));
    exists.addBindValue(gameId);
    if (!exists.exec())
        return failure<SteamPriceHistorySnapshot>(queryFailure(exists));
    if (!exists.next())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::NotFound);
    exists.finish();
    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    SteamPriceHistorySnapshot snapshot;
    SteamPriceHistoryStatistics &statistics = snapshot.statistics;
    statistics.countryCode = countryCode;
    statistics.currencyCode = currencyCode;

    QSqlQuery aggregate(m_database);
    aggregate.setForwardOnly(true);
    aggregate.prepare(QStringLiteral(
        "SELECT COUNT(*),COALESCE(SUM(CASE WHEN current_price_minor IS NOT NULL "
        "THEN 1 ELSE 0 END),0),MIN(current_price_minor),MAX(current_price_minor),"
        "MIN(observed_at_utc),MAX(observed_at_utc) FROM steam_price_observations "
        "WHERE steam_game_id=? AND country_code=? AND currency_code IS ?"));
    aggregate.addBindValue(gameId);
    aggregate.addBindValue(countryCode);
    aggregate.addBindValue(nullableString(currencyCode));
    if (!aggregate.exec())
        return failure<SteamPriceHistorySnapshot>(queryFailure(aggregate));
    if (!aggregate.next())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Storage);
    statistics.observationCount = aggregate.value(0).toLongLong();
    statistics.comparablePriceCount = aggregate.value(1).toLongLong();
    if (!aggregate.value(2).isNull())
        statistics.lowestPriceMinor = aggregate.value(2).toLongLong();
    if (!aggregate.value(3).isNull())
        statistics.highestPriceMinor = aggregate.value(3).toLongLong();
    statistics.firstObservationAtUtc = aggregate.value(4).toString();
    statistics.mostRecentObservationAtUtc = aggregate.value(5).toString();
    statistics.hasSufficientHistory = statistics.comparablePriceCount >= 2;
    aggregate.finish();
    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    QSqlQuery latestObservation(m_database);
    latestObservation.setForwardOnly(true);
    latestObservation.prepare(QStringLiteral(
        "SELECT price_state,observed_at_utc FROM steam_price_observations "
        "WHERE steam_game_id=? AND country_code=? AND currency_code IS ? "
        "ORDER BY observed_at_utc DESC,id DESC LIMIT 1"));
    latestObservation.addBindValue(gameId);
    latestObservation.addBindValue(countryCode);
    latestObservation.addBindValue(nullableString(currencyCode));
    if (!latestObservation.exec())
        return failure<SteamPriceHistorySnapshot>(queryFailure(latestObservation));
    if (latestObservation.next()) {
        statistics.latestObservationState = latestObservation.value(0).toString();
        statistics.latestObservationAtUtc = latestObservation.value(1).toString();
    }
    latestObservation.finish();
    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    QSqlQuery latestPrice(m_database);
    latestPrice.setForwardOnly(true);
    latestPrice.prepare(QStringLiteral(
        "SELECT current_price_minor,price_state,observed_at_utc "
        "FROM steam_price_observations WHERE steam_game_id=? AND country_code=? "
        "AND currency_code IS ? AND current_price_minor IS NOT NULL "
        "ORDER BY observed_at_utc DESC,id DESC LIMIT 1"));
    latestPrice.addBindValue(gameId);
    latestPrice.addBindValue(countryCode);
    latestPrice.addBindValue(nullableString(currencyCode));
    if (!latestPrice.exec())
        return failure<SteamPriceHistorySnapshot>(queryFailure(latestPrice));
    if (latestPrice.next()) {
        statistics.latestPriceMinor = latestPrice.value(0).toLongLong();
        statistics.latestPriceState = latestPrice.value(1).toString();
        statistics.latestPriceAtUtc = latestPrice.value(2).toString();
    }
    latestPrice.finish();
    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    struct PricePoint final {
        qint64 id{0};
        qint64 priceMinor{0};
        QString observedAtUtc;
    };
    const auto loadIntervalPoint = [&](bool first,
                                       std::optional<PricePoint> *point,
                                       domain::ErrorCategory *errorCategory) {
        QString sql = QStringLiteral(
            "SELECT id,current_price_minor,observed_at_utc FROM steam_price_observations "
            "WHERE steam_game_id=? AND country_code=? AND currency_code IS ? "
            "AND current_price_minor IS NOT NULL");
        if (!intervalStartUtc.isEmpty())
            sql += QStringLiteral(" AND observed_at_utc>=?");
        sql += first ? QStringLiteral(" ORDER BY observed_at_utc ASC,id ASC LIMIT 1")
                     : QStringLiteral(" ORDER BY observed_at_utc DESC,id DESC LIMIT 1");

        QSqlQuery query(m_database);
        query.setForwardOnly(true);
        query.prepare(sql);
        query.addBindValue(gameId);
        query.addBindValue(countryCode);
        query.addBindValue(nullableString(currencyCode));
        if (!intervalStartUtc.isEmpty()) query.addBindValue(intervalStartUtc);
        if (!query.exec()) {
            *errorCategory = queryFailure(query);
            return false;
        }
        if (query.next()) {
            *point = PricePoint{query.value(0).toLongLong(),
                                query.value(1).toLongLong(),
                                query.value(2).toString()};
        }
        return true;
    };

    std::optional<PricePoint> intervalFirst;
    std::optional<PricePoint> intervalLast;
    domain::ErrorCategory intervalError = domain::ErrorCategory::None;
    if (!loadIntervalPoint(true, &intervalFirst, &intervalError)
        || !loadIntervalPoint(false, &intervalLast, &intervalError)) {
        return failure<SteamPriceHistorySnapshot>(intervalError);
    }
    if (intervalFirst && intervalLast && intervalFirst->id != intervalLast->id) {
        statistics.hasComparableInterval = true;
        statistics.intervalStartAtUtc = intervalFirst->observedAtUtc;
        statistics.intervalEndAtUtc = intervalLast->observedAtUtc;
        statistics.intervalStartPriceMinor = intervalFirst->priceMinor;
        statistics.intervalEndPriceMinor = intervalLast->priceMinor;
        const qint64 change = intervalLast->priceMinor - intervalFirst->priceMinor;
        statistics.intervalAbsoluteChangeMinor = change;
        if (intervalFirst->priceMinor != 0) {
            const long double percentage =
                static_cast<long double>(change) * 100.0L
                / static_cast<long double>(intervalFirst->priceMinor);
            statistics.intervalPercentageChange = static_cast<double>(percentage);
        }
    }

    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    constexpr int pageSize = 256;
    QString cursorAtUtc;
    qint64 cursorId = 0;
    while (true) {
        if (cancellationRequested && cancellationRequested())
            return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

        QString sql = QStringLiteral(
            "SELECT id,observed_at_utc,price_state,currency_code,current_price_minor "
            "FROM steam_price_observations WHERE steam_game_id=? AND country_code=? "
            "AND currency_code IS ?");
        if (!intervalStartUtc.isEmpty())
            sql += QStringLiteral(" AND observed_at_utc>=?");
        if (!cursorAtUtc.isEmpty())
            sql += QStringLiteral(" AND (observed_at_utc>? OR "
                                  "(observed_at_utc=? AND id>?))");
        sql += QStringLiteral(" ORDER BY observed_at_utc ASC,id ASC LIMIT %1").arg(pageSize);

        QSqlQuery page(m_database);
        page.setForwardOnly(true);
        page.prepare(sql);
        page.addBindValue(gameId);
        page.addBindValue(countryCode);
        page.addBindValue(nullableString(currencyCode));
        if (!intervalStartUtc.isEmpty()) page.addBindValue(intervalStartUtc);
        if (!cursorAtUtc.isEmpty()) {
            page.addBindValue(cursorAtUtc);
            page.addBindValue(cursorAtUtc);
            page.addBindValue(cursorId);
        }
        if (!page.exec())
            return failure<SteamPriceHistorySnapshot>(queryFailure(page));

        int pageCount = 0;
        while (page.next()) {
            SteamPriceHistoryPoint point;
            point.id = page.value(0).toLongLong();
            point.observedAtUtc = page.value(1).toString();
            point.priceState = page.value(2).toString();
            point.currencyCode = page.value(3).toString();
            if (!page.value(4).isNull()) point.priceMinor = page.value(4).toLongLong();
            QDateTime observedAt = QDateTime::fromString(
                point.observedAtUtc, Qt::ISODateWithMs);
            if (!observedAt.isValid())
                observedAt = QDateTime::fromString(point.observedAtUtc, Qt::ISODate);
            if (!observedAt.isValid())
                return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Storage);
            point.observedAtUtcMs = observedAt.toUTC().toMSecsSinceEpoch();
            cursorAtUtc = point.observedAtUtc;
            cursorId = point.id;
            snapshot.points.push_back(std::move(point));
            ++pageCount;
        }
        if (page.lastError().isValid())
            return failure<SteamPriceHistorySnapshot>(queryFailure(page));
        page.finish();
        if (pageCount < pageSize) break;
    }

    if (cancellationRequested && cancellationRequested())
        return failure<SteamPriceHistorySnapshot>(domain::ErrorCategory::Cancelled);

    RepositoryResult<SteamPriceHistorySnapshot> result;
    result.value = std::move(snapshot);
    return result;
}

} // namespace something::storage
