#include "steam_release_controller.h"

#include "../services/steam_release_service.h"

#include <QHash>

namespace something::controllers {

void SteamReleaseController::requestSnapshot()
{
    if (!m_ready || m_snapshotBusy) return;
    m_snapshotBusy = true;
    m_errorMessage.clear();
    Pending pending;
    pending.kind = Kind::Snapshot;
    if (!submitStorage(Kind::Snapshot,
            services::SteamReleaseService::loadSnapshot(m_graph->profileDirectory()), pending)) {
        m_snapshotBusy = false;
        m_errorMessage = QStringLiteral("Saved Release Radar entries could not be loaded.");
    }
    emit stateChanged();
}

void SteamReleaseController::handleSnapshot(const QVariantMap &values,
    domain::AppError error)
{
    m_snapshotBusy = false;
    if (error.isError() || error.isCancelled()) {
        setSafeError(error, QStringLiteral("Saved Release Radar entries could not be loaded."));
    } else {
        m_releases.replace(values.value(QStringLiteral("releases")).toList());
        m_snapshotLoaded = true;
        m_errorMessage.clear();
    }
    emit stateChanged();
}

void SteamReleaseController::handleRefreshSnapshot(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    if (pending.refreshGeneration != m_refreshGeneration) return;
    m_refreshCommitPending = false;
    m_refreshBusy = false;
    if (error.isError() || error.isCancelled()) {
        m_refreshStatus.clear();
        m_errorMessage = QStringLiteral(
            "Release updates could not be saved. Cached information was kept.");
        emit stateChanged();
        return;
    }
    {
        const QVector<QVariantMap> previous = m_releases.allRows();
        const QVariantList fresh = values.value(QStringLiteral("releases")).toList();
        QHash<quint32, QVariantMap> nextByAppId;
        for (const QVariant &item : fresh) {
            const QVariantMap release = item.toMap();
            nextByAppId.insert(release.value(QStringLiteral("appId")).toUInt(), release);
        }
        for (const QVariantMap &oldRelease : previous) {
            const quint32 appId = oldRelease.value(QStringLiteral("appId")).toUInt();
            const QString oldFilename = releaseArtworkFilename(oldRelease);
            if (oldFilename.isEmpty()) continue;
            const QString newFilename = releaseArtworkFilename(nextByAppId.value(appId));
            if (oldFilename != newFilename) emit artworkInvalidated(oldFilename);
        }
        for (const QVariantMap &oldRelease : previous) {
            const quint32 appId = oldRelease.value(QStringLiteral("appId")).toUInt();
            const auto next = nextByAppId.constFind(appId);
            if (next != nextByAppId.cend()) emit releaseRefreshCommitted(oldRelease, next.value());
        }
        m_releases.replace(fresh);
        emit releaseCalendarDataChanged();
    }
    m_refreshStatus = QStringLiteral("Updated %1; %2 failed of %3 releases.")
        .arg(m_refreshUpdatedCount).arg(m_refreshFailedCount).arg(m_refreshWork.size());
    m_errorMessage.clear();
    emit stateChanged();
}

QString SteamReleaseController::releaseArtworkFilename(const QVariantMap &release)
{
    return release.value(QStringLiteral("artworkFilename")).toString();
}

} // namespace something::controllers
