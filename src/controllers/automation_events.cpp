#include "automation_controller.h"

#include <QDateTime>
#include <QTimeZone>

#include <optional>
#include <utility>

namespace something::controllers {
namespace {

bool releaseDateChanged(const QVariantMap &before, const QVariantMap &after)
{
    static const QStringList fields{QStringLiteral("releaseDateText"),
        QStringLiteral("datePrecision"), QStringLiteral("exactDate"),
        QStringLiteral("windowStart"), QStringLiteral("windowEnd")};
    for (const QString &field : fields)
        if (before.value(field) != after.value(field)) return true;
    return false;
}

domain::AutomationEvent makeUsageEvent(
    QString id, QString type, const QString &applicationId, const QString &sessionId,
    const QString &timestampUtc, int chainDepth, const std::optional<QVariant> &name)
{
    domain::AutomationEvent event;
    event.id = std::move(id);
    event.type = std::move(type);
    event.sourceModule = QStringLiteral("application-usage");
    event.sourceEntityId = applicationId;
    event.occurredAtUtc = QDateTime::fromString(timestampUtc, Qt::ISODateWithMs).toUTC();
    event.chainDepth = chainDepth;
    event.payload = {{QStringLiteral("application.id"), applicationId},
        {QStringLiteral("application.sessionId"), sessionId}};
    if (name) event.payload.insert(QStringLiteral("application.name"), *name);
    return event;
}

std::optional<domain::AutomationEvent> makePriceEvent(
    const QVariantMap &previous, const QVariantMap &current)
{
    if (previous.value(QStringLiteral("priceCountryCode")) != current.value(QStringLiteral("priceCountryCode"))
        || previous.value(QStringLiteral("currency")) != current.value(QStringLiteral("currency"))
        || previous.value(QStringLiteral("priceStatus")).toString() != QStringLiteral("priced")
        || current.value(QStringLiteral("priceStatus")).toString() != QStringLiteral("priced")) return std::nullopt;
    const qint64 oldPrice = previous.value(QStringLiteral("currentPriceMinor")).toLongLong();
    const qint64 price = current.value(QStringLiteral("currentPriceMinor")).toLongLong();
    if (oldPrice <= 0 || price <= 0) return std::nullopt;
    const QString country = current.value(QStringLiteral("priceCountryCode")).toString();
    const QString currency = current.value(QStringLiteral("currency")).toString();
    const QString timestamp = current.value(QStringLiteral("lastCheckedAt")).toString();
    const qint64 appId = current.value(QStringLiteral("steamAppId")).toLongLong();
    domain::AutomationEvent event;
    event.id = QStringLiteral("steam:price:%1:%2:%3").arg(appId).arg(country, timestamp);
    event.type = QStringLiteral("steam.price_target_reached");
    event.sourceModule = QStringLiteral("steam-price-tracking");
    event.sourceEntityId = QString::number(appId);
    event.occurredAtUtc = QDateTime::fromString(timestamp, Qt::ISODateWithMs).toUTC();
    event.payload = {{QStringLiteral("steam.appId"), appId},
        {QStringLiteral("steam.gameName"), current.value(QStringLiteral("name"))},
        {QStringLiteral("steam.priceMinor"), price},
        {QStringLiteral("steam.previousPriceMinor"), oldPrice},
        {QStringLiteral("steam.currency"), currency},
        {QStringLiteral("steam.country"), country},
        {QStringLiteral("steam.priceMinor"), price}};
    return event;
}

domain::AutomationEvent makeReleaseEvent(const QVariantMap &current, const QString &timestamp)
{
    const qint64 appId = current.value(QStringLiteral("appId")).toLongLong();
    domain::AutomationEvent event;
    event.id = QStringLiteral("steam:release:%1:%2").arg(appId).arg(timestamp);
    event.type = QStringLiteral("steam.release_date_changed");
    event.sourceModule = QStringLiteral("steam-release-radar");
    event.sourceEntityId = QString::number(appId);
    event.occurredAtUtc = QDateTime::fromString(timestamp, Qt::ISODateWithMs).toUTC();
    event.payload = {{QStringLiteral("steam.appId"), appId},
        {QStringLiteral("steam.gameName"), current.value(QStringLiteral("title"))},
        {QStringLiteral("steam.releaseDate"), current.value(QStringLiteral("releaseDateText"))},
        {QStringLiteral("steam.datePrecision"), current.value(QStringLiteral("datePrecision"))}};
    return event;
}

std::optional<domain::AutomationEvent> makeNewsEvent(
    quint32 appId, const QVariantMap &article, const QString &timestampUtc)
{
    const QString newsId = article.value(QStringLiteral("newsId")).toString();
    if (newsId.isEmpty()) return std::nullopt;
    domain::AutomationEvent event;
    event.id = QStringLiteral("steam:news:%1:%2").arg(appId).arg(newsId);
    event.type = QStringLiteral("steam.game_news_available");
    event.sourceModule = QStringLiteral("steam-game-updates");
    event.sourceEntityId = QString::number(appId);
    event.occurredAtUtc = QDateTime::fromString(timestampUtc, Qt::ISODateWithMs).toUTC();
    event.payload = {{QStringLiteral("steam.appId"), appId},
        {QStringLiteral("steam.gameName"), article.value(QStringLiteral("gameName"))},
        {QStringLiteral("steam.newsId"), newsId},
        {QStringLiteral("steam.newsTitle"), article.value(QStringLiteral("title"))}};
    return event;
}

struct ScheduleSlot {
    QDateTime localTime;
    QString minute;
};

ScheduleSlot makeScheduleSlot(const QDateTime &utcNow, const QTimeZone &timeZone)
{
    const QDateTime localNow = timeZone.isValid() ? utcNow.toTimeZone(timeZone) : utcNow.toLocalTime();
    return {localNow, localNow.toString(QStringLiteral("yyyy-MM-dd HH:mm"))};
}

std::optional<domain::AutomationEvent> makeScheduledEvent(
    const domain::AutomationRule &rule, const ScheduleSlot &slot)
{
    const QDateTime &localNow = slot.localTime;
    if (!rule.enabled || rule.triggerType != QStringLiteral("schedule.time_reached")) return std::nullopt;
    if (!domain::AutomationRules::scheduledTimeMatchesMinute(
            rule.triggerConfig.value(QStringLiteral("time")).toString(), localNow)) return std::nullopt;
    const QString date = rule.triggerConfig.value(QStringLiteral("date")).toString();
    if (!date.isEmpty() && date != localNow.date().toString(Qt::ISODate)) return std::nullopt;
    const QVariantList weekdays = rule.triggerConfig.value(QStringLiteral("weekdays")).toList();
    if (date.isEmpty() && !weekdays.isEmpty()) {
        bool selected = false;
        for (const auto &day : weekdays) if (day.toInt() == localNow.date().dayOfWeek()) selected = true;
        if (!selected) return std::nullopt;
    }
    domain::AutomationEvent event;
    event.id = QStringLiteral("schedule:%1:%2").arg(rule.id, slot.minute);
    event.type = QStringLiteral("schedule.time_reached");
    event.sourceModule = QStringLiteral("automation-scheduler");
    event.sourceEntityId = rule.id;
    event.occurredAtUtc = localNow.toUTC();
    event.payload = {{QStringLiteral("schedule.id"), rule.id},
        {QStringLiteral("schedule.localTime"), slot.minute}};
    return event;
}

} // namespace

void AutomationController::onTaskCompletionCommitted(const QString &eventId,
    const QVariantMap &task, bool previousCompleted, bool currentCompleted)
{
    if (previousCompleted || !currentCompleted || !task.value(QStringLiteral("completed")).toBool()) return;
    receiveEvent(taskEvent(QStringLiteral("task:completed:") + eventId, task,
                           QStringLiteral("task.completed"),
                           taskEventTime(task.value(QStringLiteral("completedAtUtc")).toString())));
}

void AutomationController::onApplicationSessionStarted(const QString &applicationId,
    const QString &sessionId, const QString &timestampUtc)
{
    int chainDepth = 0;
    const auto launchDepth = m_automatedLaunchDepthByIdentity.find(applicationId);
    if (launchDepth != m_automatedLaunchDepthByIdentity.end()) {
        if (launchDepth->second.isValid()
            && launchDepth->second > QDateTime::currentDateTimeUtc())
            chainDepth = launchDepth->first;
        m_automatedLaunchDepthByIdentity.erase(launchDepth);
    }
    m_chainDepthBySession.insert(sessionId, chainDepth);
    QString applicationName;
    if (m_usage) {
        for (const QVariant &value : m_usage->liveApplications()) {
            const QVariantMap row = value.toMap();
            if (row.value(QStringLiteral("applicationId")).toString() == applicationId) {
                applicationName = row.value(QStringLiteral("name")).toString();
                break;
            }
        }
    }
    receiveEvent(makeUsageEvent(QStringLiteral("usage:session:") + sessionId,
        QStringLiteral("application.session_started"), applicationId, sessionId,
        timestampUtc, chainDepth, QVariant(applicationName)));
}

void AutomationController::onApplicationStateChanged(const QString &applicationId,
    const QString &sessionId, const QString &state, const QString &timestampUtc)
{
    if (state.compare(QStringLiteral("Unknown"), Qt::CaseInsensitive) == 0) return;
    const bool entersForeground = state.startsWith(QStringLiteral("Foreground"),
                                                    Qt::CaseInsensitive);
    const bool wasForeground = m_foregroundBySession.value(sessionId, false);
    m_foregroundBySession.insert(sessionId, entersForeground);
    if (!domain::AutomationRules::isForegroundEntry(wasForeground, state)) return;
    const int chainDepth = m_chainDepthBySession.value(sessionId, 0);
    std::optional<QVariant> applicationName;
    if (m_usage) {
        for (const QVariant &value : m_usage->liveApplications()) {
            const QVariantMap row = value.toMap();
            if (row.value(QStringLiteral("applicationId")).toString() == applicationId) {
                applicationName = row.value(QStringLiteral("name"));
                break;
            }
        }
    }
    receiveEvent(makeUsageEvent(QStringLiteral("usage:foreground:") + sessionId + QLatin1Char(':') + timestampUtc,
        QStringLiteral("application.foreground_entered"), applicationId, sessionId,
        timestampUtc, chainDepth, applicationName));
}

void AutomationController::onSteamPriceRefreshCommitted(
    const QVariantMap &previous, const QVariantMap &current)
{
    if (auto event = makePriceEvent(previous, current)) receiveEvent(std::move(*event));
}

void AutomationController::onSteamReleaseRefreshCommitted(
    const QVariantMap &previous, const QVariantMap &current)
{
    if (previous.isEmpty() || current.isEmpty() || !releaseDateChanged(previous, current)) return;
    receiveEvent(makeReleaseEvent(current, utcNow()));
}

void AutomationController::onSteamNewsRefreshCommitted(
    quint32 appId, const QVariantList &newArticles, const QString &timestampUtc)
{
    for (const QVariant &value : newArticles) {
        const QVariantMap article = value.toMap();
        if (auto event = makeNewsEvent(appId, article, timestampUtc)) receiveEvent(std::move(*event));
    }
}

void AutomationController::checkScheduledRules()
{
    if (!m_ready || m_stopping || m_paused) return;
    QDateTime utcNow = m_clock ? m_clock->nowUtc().toUTC() : QDateTime::currentDateTimeUtc();
    const QTimeZone timeZone = m_clock ? m_clock->localTimeZone() : QTimeZone::systemTimeZone();
    const ScheduleSlot slot = makeScheduleSlot(utcNow, timeZone);
    if (m_firstScheduleScan) {
        m_firstScheduleScan = false;
        m_lastScheduleMinute = slot.minute;
        return; // missed and startup-time slots are skipped, never replayed
    }
    if (slot.minute == m_lastScheduleMinute) return;
    m_lastScheduleMinute = slot.minute;
    for (const auto &rule : m_rules) {
        if (auto event = makeScheduledEvent(rule, slot)) receiveEvent(std::move(*event));
    }
}

domain::AutomationEvent AutomationController::taskEvent(const QString &eventId,
    const QVariantMap &task, const QString &type, const QDateTime &occurredAtUtc)
{
    domain::AutomationEvent event;
    event.id = eventId;
    event.type = type;
    event.sourceModule = QStringLiteral("tasks");
    event.sourceEntityId = QString::number(task.value(QStringLiteral("id")).toLongLong());
    event.occurredAtUtc = occurredAtUtc;
    event.payload = {{QStringLiteral("task.id"), task.value(QStringLiteral("id"))},
        {QStringLiteral("task.title"), task.value(QStringLiteral("title"))},
        {QStringLiteral("task.priority"), task.value(QStringLiteral("priority"))},
        {QStringLiteral("task.tags"), task.value(QStringLiteral("tags"))},
        {QStringLiteral("task.dueDate"), task.value(QStringLiteral("dueDate"))}};
    if (task.contains(QStringLiteral("completedAtUtc")))
        event.payload.insert(QStringLiteral("task.completedAt"),
            task.value(QStringLiteral("completedAtUtc")));
    return event;
}

QDateTime AutomationController::taskEventTime(const QString &timestampUtc)
{
    const QDateTime parsed = QDateTime::fromString(timestampUtc, Qt::ISODateWithMs).toUTC();
    return parsed.isValid() ? parsed : QDateTime::currentDateTimeUtc();
}

} // namespace something::controllers
