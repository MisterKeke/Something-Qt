#include "repositories.h"
#include "repository_sql_helpers_p.h"

#include <QDateTime>
#include <QRegularExpression>
#include <QSqlDriver>
#include <QSqlQuery>
#include <QThread>
#include <QVariant>

#include <optional>
#include <utility>

namespace something::storage {
namespace {
using repository_detail::failure;
using repository_detail::nullableString;
using repository_detail::queryFailure;
} // namespace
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
