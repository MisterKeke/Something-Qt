#pragma once

#include <QDateTime>
#include <QString>
#include <QTimeZone>
#include <QVector>

namespace something::domain {

struct UsageInterval {
    qint64 elapsedMs;
    QString state;
    bool omittedGap;
};

struct UsageTimeBucket {
    QDateTime startUtc;
    QDateTime endUtc;
    QDate localDay;
    int localHour;
    qint64 durationMs;
    bool estimated;
};

bool isKnownUsageState(const QString &state);
UsageInterval assessUsageInterval(qint64 elapsedMs, const QString &state, qint64 wallSpanMs,
                                  int previousUtcOffset, int currentUtcOffset);
QVector<UsageTimeBucket> bucketUsageTime(qint64 durationMs, const QDateTime &startUtc,
                                        const QDateTime &endUtc, const QTimeZone &localZone);

} // namespace something::domain
