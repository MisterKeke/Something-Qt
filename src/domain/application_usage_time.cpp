#include "application_usage_time.h"

#include <algorithm>
#include <cstdlib>

namespace something::domain {
namespace {

bool wallSpanMatches(qint64 wallSpanMs, qint64 elapsedMs)
{
    return wallSpanMs > 0 && std::llabs(wallSpanMs - elapsedMs) <= 3000;
}

} // namespace

bool isKnownUsageState(const QString &state)
{
    return state == QStringLiteral("ForegroundFullscreen")
        || state == QStringLiteral("ForegroundWindowed")
        || state == QStringLiteral("BackgroundVisible")
        || state == QStringLiteral("Minimized")
        || state == QStringLiteral("Unknown");
}

UsageInterval assessUsageInterval(qint64 elapsedMs, const QString &state, qint64 wallSpanMs,
                                  int previousUtcOffset, int currentUtcOffset)
{
    // A suspended or stalled observer cannot infer a state for a long gap.
    if (elapsedMs > 15000) return {elapsedMs, {}, true};
    if (elapsedMs <= 0) return {elapsedMs, {}, false};
    const bool known = isKnownUsageState(state) && wallSpanMatches(wallSpanMs, elapsedMs)
        && previousUtcOffset == currentUtcOffset;
    return {elapsedMs, known ? state : QStringLiteral("Unknown"), false};
}

QVector<UsageTimeBucket> bucketUsageTime(qint64 durationMs, const QDateTime &startUtc,
                                        const QDateTime &endUtc, const QTimeZone &localZone)
{
    if (durationMs <= 0) return {};
    const qint64 wallSpan = startUtc.msecsTo(endUtc);
    if (!wallSpanMatches(wallSpan, durationMs)) {
        const QDateTime localEnd = endUtc.toTimeZone(localZone);
        return {{endUtc.addMSecs(-durationMs), endUtc,
                 localEnd.date(), localEnd.time().hour(), durationMs, true}};
    }

    QVector<UsageTimeBucket> buckets;
    qint64 allocated = 0;
    QDateTime cursor = startUtc;
    while (cursor < endUtc) {
        const QDateTime localCursor = cursor.toTimeZone(localZone);
        const QDateTime nextHour = localCursor.time().hour() == 23
            ? QDateTime(localCursor.date().addDays(1), QTime(0, 0), localZone)
            : QDateTime(localCursor.date(), QTime(localCursor.time().hour() + 1, 0), localZone);
        QDateTime pieceEnd = endUtc;
        const QDateTime nextHourUtc = nextHour.toUTC();
        if (nextHourUtc > cursor && nextHourUtc < endUtc) pieceEnd = nextHourUtc;
        qint64 pieceDuration = pieceEnd == endUtc
            ? durationMs - allocated
            : qRound64(double(durationMs) * double(cursor.msecsTo(pieceEnd)) / double(wallSpan));
        pieceDuration = std::max<qint64>(0, pieceDuration);
        allocated += pieceDuration;
        if (pieceDuration > 0) {
            buckets.push_back({cursor, pieceEnd, localCursor.date(), localCursor.time().hour(),
                               pieceDuration, false});
        }
        if (pieceEnd <= cursor) break;
        cursor = pieceEnd;
    }
    return buckets;
}

} // namespace something::domain
