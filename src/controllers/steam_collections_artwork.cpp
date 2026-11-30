#include "steam_collections_controller.h"

#include "../domain/steam_game_catalog.h"

#include <QTimer>
#include <QUrl>

#include <utility>

namespace something::controllers {

namespace {

constexpr int kMaximumArtworkRequests = 3;
constexpr int kMaximumArtworkScansPerTurn = 32;

} // namespace

void SteamCollectionsController::queueArtworkScan()
{
    if (!m_ready || !m_snapshotLoaded) return;
    m_nextArtworkIndex = 0;
    m_artworkScanActive = true;
    dispatchArtworkScan();
}

void SteamCollectionsController::dispatchArtworkScan()
{
    if (!m_ready || !m_snapshotLoaded || !m_artworkScanActive) return;
    int scanned = 0;
    while (m_activeArtworkApps.size() < kMaximumArtworkRequests
           && m_nextArtworkIndex < m_catalog.size()
           && scanned < kMaximumArtworkScansPerTurn) {
        const QVariantMap game = m_catalog.at(m_nextArtworkIndex++).toMap();
        ++scanned;
        const quint32 appId = game.value(QStringLiteral("appId")).toUInt();
        if (appId == 0 || !game.value(QStringLiteral("artworkSource")).toString().isEmpty()
            || m_activeArtworkApps.contains(appId)) {
            continue;
        }
        const QString url = domain::normalizeSteamArtworkUrl(
            game.value(QStringLiteral("artworkUrl")).toString());
        if (url.isEmpty()) continue;
        Pending pending;
        pending.appId = appId;
        pending.artworkUrl = url;
        m_activeArtworkApps.insert(appId);
        providers::ProviderRequest request{
            providers::ProviderId::SteamArtwork, QUrl(url)};
        if (!submitNetwork(Kind::ArtworkNetwork, std::move(request), pending))
            m_activeArtworkApps.remove(appId);
    }
    if (m_nextArtworkIndex < m_catalog.size()
        && m_activeArtworkApps.size() < kMaximumArtworkRequests
        && scanned >= kMaximumArtworkScansPerTurn) {
        scheduleArtworkScan();
        return;
    }
    if (m_nextArtworkIndex >= m_catalog.size() && m_activeArtworkApps.isEmpty())
        m_artworkScanActive = false;
}

void SteamCollectionsController::scheduleArtworkScan()
{
    if (m_artworkDispatchScheduled || !m_ready || !m_artworkScanActive) return;
    m_artworkDispatchScheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_artworkDispatchScheduled = false;
        dispatchArtworkScan();
    });
}

void SteamCollectionsController::finishArtwork(quint32 appId)
{
    m_activeArtworkApps.remove(appId);
    // Network admission can fail synchronously. Resume on the next event-loop
    // turn so a large offline catalog cannot recursively dispatch itself.
    scheduleArtworkScan();
}

} // namespace something::controllers
