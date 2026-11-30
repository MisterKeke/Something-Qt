#include "steam_games_controller.h"

#include "../services/steam_service.h"

#include <utility>

namespace something::controllers {

namespace {

constexpr int kMaximumSteamRefreshRequests = 4;

} // namespace

void SteamGamesController::refreshPrices()
{
    if (!m_ready || m_refreshBusy || m_countryBusy || m_deleteBusy) return;
    if (!m_snapshotLoaded) {
        m_manualRefreshAfterLoad = true;
        requestSnapshot(false, true);
        return;
    }
    beginRefresh();
}

void SteamGamesController::beginRefresh()
{
    if (!m_ready || m_refreshBusy || m_countryBusy || m_deleteBusy) return;
    ++m_refreshGeneration;
    m_refreshCountry = m_countryCode;
    m_refreshWork.clear();
    m_refreshUpdates.clear();
    m_refreshFinished.clear();
    m_nextRefreshIndex = 0;
    m_activeRefreshRequests = 0;
    m_refreshFinishedCount = 0;
    m_refreshUpdatedCount = 0;
    m_refreshFailedCount = 0;
    m_refreshCommitPending = false;
    m_errorMessage.clear();
    m_refreshStatus.clear();
    for (int row = 0; row < m_games.count(); ++row)
        m_refreshWork.push_back({m_games.rowAt(row), {}});
    if (m_refreshWork.isEmpty()) {
        m_refreshStatus = QStringLiteral("There are no tracked games to refresh.");
        emit stateChanged();
        return;
    }
    m_refreshUpdates.resize(m_refreshWork.size());
    m_refreshFinished.fill(false, m_refreshWork.size());
    m_refreshBusy = true;
    m_refreshStatus = QStringLiteral("Checking 0 of %1 games…").arg(m_refreshWork.size());
    emit stateChanged();
    dispatchRefreshQueue();
}

void SteamGamesController::dispatchRefreshQueue()
{
    if (!m_ready || !m_refreshBusy || m_refreshCommitPending) return;
    while (m_activeRefreshRequests < kMaximumSteamRefreshRequests
           && m_nextRefreshIndex < m_refreshWork.size()) {
        const int index = m_nextRefreshIndex++;
        RefreshWork &work = m_refreshWork[index];
        work.attemptedAt = currentTimestamp();
        const QVariantMap game = work.game;
        const quint32 appId = game.value(QStringLiteral("steamAppId")).toUInt();
        Pending pending;
        pending.kind = Kind::RefreshNetwork;
        pending.appId = appId;
        pending.gameId = game.value(QStringLiteral("id")).toLongLong();
        pending.refreshIndex = index;
        pending.refreshGeneration = m_refreshGeneration;
        pending.attemptedAt = work.attemptedAt;
        pending.countryCode = m_refreshCountry;
        pending.game = game;
        ++m_activeRefreshRequests;
        providers::ProviderRequest request{providers::ProviderId::SteamStore,
                                           appDetailsUrl(appId, m_refreshCountry), true};
        if (!submitNetwork(Kind::RefreshNetwork, std::move(request), pending)) {
            completeRefreshItem(index, nullptr,
                QStringLiteral("Steam price lookup could not be started."));
        }
    }
    if (m_nextRefreshIndex >= m_refreshWork.size() && m_activeRefreshRequests == 0)
        finishRefreshBatch();
}

void SteamGamesController::completeRefreshItem(int index,
                                               const domain::SteamGameDetails *details,
                                               QString safeError)
{
    if (index < 0 || index >= m_refreshWork.size() || m_refreshFinished.at(index)) return;
    if (!m_refreshBusy || !m_ready) return;
    m_refreshFinished[index] = true;
    const RefreshWork &work = m_refreshWork.at(index);
    const QVariantMap &current = work.game;
    storage::SteamRefreshUpdate update;
    update.gameId = current.value(QStringLiteral("id")).toLongLong();
    update.attemptedAt = work.attemptedAt;
    if (details) {
        storage::SteamGame refreshed;
        refreshed.id = update.gameId;
        refreshed.steamAppId = current.value(QStringLiteral("steamAppId")).toLongLong();
        refreshed.storeUrl = current.value(QStringLiteral("storeUrl")).toString();
        refreshed.name = details->name;
        refreshed.imageSourceUrl = details->artworkUrl;
        refreshed.priceStatus = domain::steamPriceStateName(details->priceState);
        refreshed.currency = details->currency;
        refreshed.regularPriceMinor = details->regularPriceMinor;
        refreshed.currentPriceMinor = details->currentPriceMinor;
        refreshed.discountPercent = details->discountPercent;
        refreshed.priceCountryCode = m_refreshCountry;
        update.refreshedGame = std::move(refreshed);
        ++m_refreshUpdatedCount;
    } else {
        update.safeError = safeError.isEmpty()
            ? QStringLiteral("Steam could not refresh this game's price.") : std::move(safeError);
        ++m_refreshFailedCount;
    }
    m_refreshUpdates[index] = std::move(update);
    ++m_refreshFinishedCount;
    m_refreshStatus = QStringLiteral("Checking %1 of %2 games…")
        .arg(m_refreshFinishedCount).arg(m_refreshWork.size());
    if (m_activeRefreshRequests > 0) --m_activeRefreshRequests;
    emit stateChanged();
}

void SteamGamesController::finishRefreshBatch()
{
    if (!m_refreshBusy || m_refreshCommitPending) return;
    if (m_refreshFinishedCount != m_refreshWork.size()) return;
    m_refreshCommitPending = true;
    Pending pending;
    pending.kind = Kind::RefreshCommit;
    pending.refreshGeneration = m_refreshGeneration;
    if (!submitStorage(Kind::RefreshCommit,
            services::SteamService::applyRefresh(m_graph->profileDirectory(), m_refreshUpdates),
            pending)) {
        m_refreshCommitPending = false;
        m_refreshBusy = false;
        m_errorMessage = QStringLiteral("Steam prices could not be saved. Cached prices were kept.");
        emit stateChanged();
    }
}

void SteamGamesController::handleRefreshCommit(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.refreshGeneration != m_refreshGeneration) return;
    m_refreshCommitPending = false;
    m_refreshBusy = false;
    if (error.isError()) {
        m_errorMessage = QStringLiteral("Steam prices could not be saved. Cached prices were kept.");
        m_refreshStatus.clear();
        emit stateChanged();
        return;
    }
    m_games.replace(values.value(QStringLiteral("games")).toList());
    m_refreshStatus = QStringLiteral("Updated %1, failed %2 of %3 games.")
        .arg(m_refreshUpdatedCount).arg(m_refreshFailedCount).arg(m_refreshWork.size());
    for (int index = 0; index < m_refreshUpdates.size(); ++index) {
        const storage::SteamRefreshUpdate &update = m_refreshUpdates.at(index);
        if (update.refreshedGame) {
            const QVariantMap previous = m_refreshWork.at(index).game;
            const QVariantList freshGames = values.value(QStringLiteral("games")).toList();
            for (const QVariant &value : freshGames) {
                const QVariantMap current = value.toMap();
                if (current.value(QStringLiteral("id")).toLongLong() == update.gameId) {
                    emit priceRefreshCommitted(previous, current);
                    break;
                }
            }
        }
        if (!update.refreshedGame || update.refreshedGame->imageSourceUrl.isEmpty()) continue;
        const QVariantMap &previous = m_refreshWork.at(index).game;
        if (previous.value(QStringLiteral("artworkSource")).toString().isEmpty()
            || previous.value(QStringLiteral("imageSourceUrl")).toString()
                != update.refreshedGame->imageSourceUrl) {
            queueArtwork(update.gameId,
                         static_cast<quint32>(update.refreshedGame->steamAppId),
                         update.refreshedGame->imageSourceUrl);
        }
    }
    emit stateChanged();
}

void SteamGamesController::handleRefreshResponse(const Pending &pending, const QByteArray &body,
    domain::AppError error)
{
    if (!m_refreshBusy || pending.refreshGeneration != m_refreshGeneration) return;
    if (error.isError()) {
        completeRefreshItem(pending.refreshIndex, nullptr, safeRefreshError(error));
        dispatchRefreshQueue();
        return;
    }
    if (!submitParse(Kind::RefreshParse, body, pending)) {
        completeRefreshItem(pending.refreshIndex, nullptr,
                            QStringLiteral("Steam returned unreadable game data."));
        dispatchRefreshQueue();
    }
}

void SteamGamesController::handleRefreshParse(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (!m_refreshBusy || pending.refreshGeneration != m_refreshGeneration) return;
    if (error.isError()) {
        completeRefreshItem(pending.refreshIndex, nullptr, safeRefreshError(error));
    } else {
        const domain::SteamGameDetails details = detailsFromMap(values);
        if (details.appId != pending.appId)
            completeRefreshItem(pending.refreshIndex, nullptr,
                                QStringLiteral("Steam returned a different game."));
        else
            completeRefreshItem(pending.refreshIndex, &details, {});
    }
    dispatchRefreshQueue();
}

QString SteamGamesController::safeRefreshError(domain::AppError error)
{
    return safeProviderMessage(error, QStringLiteral("Steam price refresh failed."));
}

} // namespace something::controllers
