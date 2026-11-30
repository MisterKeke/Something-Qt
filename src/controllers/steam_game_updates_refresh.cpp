#include "steam_game_updates_controller.h"

#include "../providers/steam_news_provider.h"
#include "../services/steam_game_updates_service.h"

#include <QDateTime>
#include <QTimer>

#include <utility>

namespace something::controllers {

namespace {

constexpr int kMaximumRefreshRequests = 3;
constexpr int kMaximumRefreshDispatchAttemptsPerTurn = 3;

} // namespace

void SteamGameUpdatesController::refreshGame(quint32 appId)
{
    if (gameIndex(appId) < 0) return;
    startRefresh(appId);
}

void SteamGameUpdatesController::refreshAll()
{
    startRefresh();
}

void SteamGameUpdatesController::loadOlderFromSteam(quint32 appId)
{
    if (!m_ready || !m_snapshotLoaded || m_refreshBusy || m_addBusy || m_removeBusy
        || gameIndex(appId) < 0) return;
    m_refreshBusy = true;
    m_refreshStatus = QStringLiteral("Finding older cached news…");
    m_errorMessage.clear();
    Pending pending;
    pending.appId = appId;
    pending.generation = m_refreshGeneration;
    if (!submitStorage(Kind::OldestNewsTimestamp,
            services::SteamGameUpdatesService::oldestNewsPublishedAt(appId), pending)) {
        m_refreshBusy = false;
        m_refreshStatus = QStringLiteral("Could not load older Steam news.");
        m_errorMessage = QStringLiteral("The saved news cache could not be searched.");
    }
    emit stateChanged();
}

void SteamGameUpdatesController::startRefresh(
    std::optional<quint32> appId, std::optional<qint64> olderThanUnixSeconds)
{
    if (!m_ready || !m_snapshotLoaded || m_refreshBusy || m_addBusy || m_removeBusy) return;
    if (appId && (*appId == 0 || gameIndex(*appId) < 0)) return;
    m_refreshSingleAppId = appId;
    m_refreshNextGameIndex = 0;
    m_refreshDispatchScheduled = false;
    m_refreshTotal = appId ? 1 : m_games.size();
    m_refreshOlderThanUnixSeconds = olderThanUnixSeconds;
    m_refreshFinishedCount = 0;
    m_refreshSuccessCount = 0;
    m_refreshFailureCount = 0;
    m_activeRefreshRequests = 0;
    ++m_refreshGeneration;
    if (m_refreshTotal == 0) {
        m_refreshOlderThanUnixSeconds.reset();
        m_refreshStatus = QStringLiteral("There are no followed games to refresh.");
        emit stateChanged();
        return;
    }
    m_refreshBusy = true;
    m_refreshStatus = m_refreshOlderThanUnixSeconds
        ? QStringLiteral("Loading older Steam news…")
        : QStringLiteral("Checking Steam news…");
    m_errorMessage.clear();
    emit stateChanged();
    dispatchRefreshQueue();
}

void SteamGameUpdatesController::dispatchRefreshQueue()
{
    if (!m_refreshBusy) return;
    int attempts = 0;
    while (m_activeRefreshRequests < kMaximumRefreshRequests
           && attempts < kMaximumRefreshDispatchAttemptsPerTurn
           && m_refreshBusy) {
        const bool hasNext = m_refreshSingleAppId
            ? m_refreshNextGameIndex == 0
            : m_refreshNextGameIndex < m_games.size();
        if (!hasNext) break;
        const int index = m_refreshSingleAppId ? gameIndex(*m_refreshSingleAppId)
                                               : m_refreshNextGameIndex;
        ++m_refreshNextGameIndex;
        ++attempts;
        if (index < 0 || index >= m_games.size()) continue;
        const quint32 appId = m_games.at(index).toMap()
            .value(QStringLiteral("appId")).toUInt();
        const auto request = providers::makeSteamNewsProviderRequest(
            appId, m_refreshOlderThanUnixSeconds);
        const QString attemptedAt = currentTimestamp();
        if (!request.succeeded()) {
            recordRefreshCheck(appId, attemptedAt, false,
                               QStringLiteral("The Steam App ID is invalid."),
                               m_refreshGeneration);
            continue;
        }
        Pending pending;
        pending.appId = appId;
        pending.attemptedAtUtc = attemptedAt;
        pending.generation = m_refreshGeneration;
        ++m_activeRefreshRequests;
        if (!submitNetwork(Kind::RefreshNetwork, request.providerRequest, pending)) {
            m_activeRefreshRequests = qMax(0, m_activeRefreshRequests - 1);
            recordRefreshCheck(appId, attemptedAt, false,
                               QStringLiteral("Steam networking is unavailable right now."),
                               m_refreshGeneration);
            continue;
        }
    }
    const bool hasMore = m_refreshSingleAppId
        ? m_refreshNextGameIndex == 0
        : m_refreshNextGameIndex < m_games.size();
    if (m_refreshBusy && hasMore
        && m_activeRefreshRequests < kMaximumRefreshRequests) {
        scheduleRefreshDispatch();
    }
}

void SteamGameUpdatesController::scheduleRefreshDispatch()
{
    if (m_refreshDispatchScheduled || !m_refreshBusy) return;
    m_refreshDispatchScheduled = true;
    const quint64 generation = m_refreshGeneration;
    QTimer::singleShot(0, this, [this, generation] {
        if (generation != m_refreshGeneration || !m_refreshBusy) return;
        m_refreshDispatchScheduled = false;
        dispatchRefreshQueue();
    });
}

void SteamGameUpdatesController::recordRefreshCheck(
    quint32 appId, const QString &attemptedAtUtc, bool succeeded,
    const QString &safeError, quint64 generation)
{
    Pending pending;
    pending.appId = appId;
    pending.attemptedAtUtc = attemptedAtUtc;
    pending.success = succeeded;
    pending.safeError = safeError;
    pending.generation = generation;
    if (!submitStorage(Kind::RecordNewsCheck,
            services::SteamGameUpdatesService::recordNewsCheck(
                m_graph->profileDirectory(), appId, attemptedAtUtc, succeeded, safeError), pending)) {
        if (generation == m_refreshGeneration) {
            setLocalRefreshFailure(appId, attemptedAtUtc,
                safeError.isEmpty()
                    ? QStringLiteral("The refresh result could not be saved to this profile.")
                    : safeError);
            completeRefreshItem(false, generation);
        }
    }
}

void SteamGameUpdatesController::completeRefreshItem(bool succeeded, quint64 generation)
{
    if (!m_refreshBusy || generation != m_refreshGeneration) return;
    ++m_refreshFinishedCount;
    if (succeeded) ++m_refreshSuccessCount;
    else ++m_refreshFailureCount;
    m_refreshStatus = QStringLiteral("Checked %1 of %2 games · %3 failed")
        .arg(m_refreshFinishedCount).arg(m_refreshTotal).arg(m_refreshFailureCount);
    if (m_refreshFinishedCount >= m_refreshTotal) finishRefresh();
    emit stateChanged();
}

void SteamGameUpdatesController::finishRefresh()
{
    m_refreshBusy = false;
    m_refreshSingleAppId.reset();
    m_refreshNextGameIndex = 0;
    m_refreshDispatchScheduled = false;
    m_refreshOlderThanUnixSeconds.reset();
    m_refreshStatus = QStringLiteral("Updated %1 of %2 games; %3 failed.")
        .arg(m_refreshSuccessCount).arg(m_refreshTotal).arg(m_refreshFailureCount);
    reloadNews();
}

void SteamGameUpdatesController::cancelRefresh()
{
    if (!m_refreshBusy) return;
    const quint64 cancelledGeneration = m_refreshGeneration;
    const auto ids = m_pending.keys();
    for (quint64 id : ids) {
        const auto it = m_pending.constFind(id);
        if (it != m_pending.cend() && it->generation == cancelledGeneration
            && (it->kind == Kind::OldestNewsTimestamp
                || it->kind == Kind::RefreshNetwork || it->kind == Kind::RefreshParse
                || it->kind == Kind::SaveNewsPage || it->kind == Kind::RecordNewsCheck)) {
            cancelPending(id);
        }
    }
    ++m_refreshGeneration;
    m_refreshSingleAppId.reset();
    m_refreshNextGameIndex = 0;
    m_refreshDispatchScheduled = false;
    m_refreshOlderThanUnixSeconds.reset();
    m_activeRefreshRequests = 0;
    m_refreshBusy = false;
    m_refreshStatus = QStringLiteral("Refresh canceled. Cached news was kept.");
    reloadNews();
    emit stateChanged();
}

void SteamGameUpdatesController::handleOldestNewsTimestamp(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.generation != m_refreshGeneration || !m_refreshBusy) return;
    if (error.isError() || error.isCancelled()) {
        m_refreshBusy = false;
        m_refreshStatus = QStringLiteral("Could not load older Steam news.");
        m_errorMessage = QStringLiteral("The saved news cache could not be searched.");
        emit stateChanged();
        return;
    }
    {
        const qint64 oldest = values.value(
            QStringLiteral("publishedAtUnixSeconds")).toLongLong();
        const qint64 now = QDateTime::currentSecsSinceEpoch();
        const qint64 cursor = oldest > 0
            ? (oldest < now ? oldest + 1 : now) : now;
        m_refreshBusy = false;
        startRefresh(pending.appId, cursor);
    }
}

void SteamGameUpdatesController::handleSavedNewsPage(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.generation != m_refreshGeneration || !m_refreshBusy) return;
    if (error.isError() || error.isCancelled()) {
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, false,
                           QStringLiteral("Steam news was received but could not be saved."),
                           pending.generation);
    } else {
        QSet<QString> insertedIds;
        for (const QString &newsId : values.value(QStringLiteral("insertedNewsIds")).toStringList())
            insertedIds.insert(newsId);
        QVariantList newlyDiscovered;
        const int gameRow = gameIndex(pending.appId);
        const QString gameName = gameRow >= 0
            ? m_games.at(gameRow).toMap().value(QStringLiteral("name")).toString() : QString();
        for (const QVariant &value : pending.sourceArticles) {
            QVariantMap article = value.toMap();
            if (!insertedIds.remove(article.value(QStringLiteral("newsId")).toString())) continue;
            article.insert(QStringLiteral("gameName"), gameName);
            newlyDiscovered.push_back(std::move(article));
        }
        if (!newlyDiscovered.isEmpty())
            emit newNewsDiscovered(pending.appId, newlyDiscovered, pending.attemptedAtUtc);
        const QVariantMap counts = values.value(QStringLiteral("unreadNewsCounts")).toMap();
        for (QVariant &value : m_games) {
            QVariantMap game = value.toMap();
            const QString appId = QString::number(game.value(QStringLiteral("appId")).toUInt());
            game.insert(QStringLiteral("unreadNewsCount"), counts.value(appId, 0));
            value = game;
        }
        emit stateChanged();
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, true, {},
                           pending.generation);
    }
}

void SteamGameUpdatesController::handleRecordedNewsCheck(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.generation != m_refreshGeneration || !m_refreshBusy) return;
    if (!error.isError() && !error.isCancelled())
        updateGame(values.value(QStringLiteral("game")).toMap());
    else
        setLocalRefreshFailure(pending.appId, pending.attemptedAtUtc,
            pending.safeError.isEmpty()
                ? QStringLiteral("The refresh result could not be saved to this profile.")
                : pending.safeError);
    completeRefreshItem(
        pending.success && !error.isError() && !error.isCancelled(), pending.generation);
}

void SteamGameUpdatesController::handleRefreshResponse(const Pending &pending, const QByteArray &body,
    domain::AppError error)
{
    if (pending.generation != m_refreshGeneration || !m_refreshBusy) return;
    m_activeRefreshRequests = qMax(0, m_activeRefreshRequests - 1);
    scheduleRefreshDispatch();
    if (error.isError() || error.isCancelled()) {
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, false,
                           safeNewsError(error), pending.generation);
    } else if (!submitValueJob(Kind::RefreshParse, body, pending)) {
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, false,
                           QStringLiteral("Steam news could not be parsed safely."),
                           pending.generation);
    }
    emit stateChanged();
}

void SteamGameUpdatesController::handleRefreshParse(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.generation != m_refreshGeneration || !m_refreshBusy) return;
    if (error.isError() || error.isCancelled()) {
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, false,
                           safeNewsError(error), pending.generation);
        return;
    }
    QVector<domain::SteamNewsArticle> articles;
    const QVariantList encoded = values.value(QStringLiteral("articles")).toList();
    articles.reserve(encoded.size());
    for (const QVariant &article : encoded)
        articles.push_back(articleFromMap(article.toMap()));
    Pending save = pending;
    save.sourceArticles = encoded;
    if (!submitStorage(Kind::SaveNewsPage,
            services::SteamGameUpdatesService::saveNewsPage(
                pending.appId, std::move(articles), currentTimestamp()), save)) {
        recordRefreshCheck(pending.appId, pending.attemptedAtUtc, false,
                           QStringLiteral("Steam news could not be saved to this profile."),
                           pending.generation);
    }
}

QString SteamGameUpdatesController::safeNewsError(domain::AppError error) const
{
    switch (error.category()) {
    case domain::ErrorCategory::Connection:
        return QStringLiteral("Could not connect to Steam News.");
    case domain::ErrorCategory::Timeout:
        return QStringLiteral("Steam News took too long to respond.");
    case domain::ErrorCategory::Http:
    case domain::ErrorCategory::Provider:
        return QStringLiteral("Steam could not provide this game's news.");
    case domain::ErrorCategory::InvalidResponse:
    case domain::ErrorCategory::ResponseTooLarge:
        return QStringLiteral("Steam returned news that could not be read safely.");
    case domain::ErrorCategory::CapabilityUnavailable:
        return QStringLiteral("Steam networking is unavailable.");
    case domain::ErrorCategory::Busy:
        return QStringLiteral("Steam updates are busy. Try again shortly.");
    default:
        return QStringLiteral("This game's news could not be refreshed.");
    }
}

} // namespace something::controllers
