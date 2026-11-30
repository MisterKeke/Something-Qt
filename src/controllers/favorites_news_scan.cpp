#include "favorites_controller.h"

#include "../domain/favorite_rules.h"
#include "../services/favorites_service.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>

#include <utility>

namespace something::controllers {

namespace {

QString isoUtc(const QDateTime &time)
{
    return time.toUTC().toString(Qt::ISODateWithMs);
}

bool validTimestamp(const QString &value)
{
    return QDateTime::fromString(value, Qt::ISODateWithMs).isValid() ||
        QDateTime::fromString(value, Qt::ISODate).isValid();
}

storage::FavoriteNewsSourceScan newsBatchFromPlan(const QVariantMap &plan)
{
    storage::FavoriteNewsSourceScan batch;
    batch.source = plan.value(QStringLiteral("source")).toString();
    batch.sourceId = plan.value(QStringLiteral("sourceId")).toString();
    batch.checkedThrough = plan.value(QStringLiteral("checkedThrough")).toString();
    batch.updateWindowStart = plan.value(QStringLiteral("updateWindowStart")).toString();
    batch.sourceHasSeenItems = plan.value(QStringLiteral("sourceHasSeenItems")).toBool();
    return batch;
}

} // namespace

void FavoritesController::startNewsScan(bool appOpen)
{
    if (m_newsScanning || m_graph->lifecycle().state() != application::ApplicationLifecycle::State::Running)
        return;
    const QDateTime now = m_clock->nowUtc().toUTC();
    auto scan = std::make_unique<NewsScan>();
    scan->generation = m_nextScanGeneration++;
    scan->appOpen = appOpen;
    scan->scanStartedAt = isoUtc(now);
    const quint64 generation = scan->generation;
    m_newsScan = std::move(scan);
    m_newsScanning = true;
    m_newsScanPartial = false;
    m_newsScanError.clear();
    emit stateChanged();

    Pending pending;
    pending.kind = PendingKind::NewsPrepare;
    pending.scanGeneration = generation;
    const quint64 id = submitStorage(pending,
        services::FavoritesService::prepareNewsScan(
            appOpen, isoUtc(now), isoUtc(now.addDays(-30))),
        QStringLiteral("favorite-news-prepare"));
    m_newsPrepareOperation = id && m_pending.contains(id) ? id : 0;
    if (!id && m_newsScan) {
        m_newsScan.reset();
        m_newsScanning = false;
        m_newsScanError = QStringLiteral("Favorite updates could not be prepared.");
        emit stateChanged();
        emit newsScanFinished(m_newsScanError, false);
    }
}

void FavoritesController::dispatchNewsFetches()
{
    if (!m_newsScan) return;
    while (m_newsScan->activeFetches < 4 && m_newsScan->nextIndex < m_newsScan->waiting.size()) {
        const QVariantMap plan = m_newsScan->waiting.at(m_newsScan->nextIndex++);
        const QString source = plan.value(QStringLiteral("source")).toString();
        const QString sourceId = plan.value(QStringLiteral("sourceId")).toString();
        const quint64 generation = m_newsScan->generation;
        Pending pending;
        pending.kind = PendingKind::NewsRequest;
        pending.source = source;
        pending.sourcePlan = plan;
        pending.scanGeneration = generation;
        providers::ProviderRequest request;
        if (source == QStringLiteral("telegram")) {
            // The shared parser uses this channel to build validated post links.
            pending.reference = sourceId;
            request = {providers::ProviderId::Telegram,
                       domain::telegramPostsUrl(sourceId), true, 0};
        } else {
            request = {providers::ProviderId::YouTubeFeed,
                       domain::youTubeFeedUrl(sourceId), true, 0};
            pending.channelId = sourceId;
        }
        ++m_newsScan->activeFetches;
        if (!submitNetwork(std::move(pending), std::move(request))) {
            auto failed = newsBatchFromPlan(plan);
            failed.error = QStringLiteral("The provider capability is unavailable.");
            completeNewsFetch(std::move(failed), plan, generation);
        }
    }
    finishNewsScanIfDrained();
}

void FavoritesController::completeNewsFetch(storage::FavoriteNewsSourceScan batch,
                                            const QVariantMap &plan,
                                            quint64 generation)
{
    Q_UNUSED(plan)
    if (!m_newsScan || m_newsScan->generation != generation) return;
    if (m_newsScan->activeFetches > 0) --m_newsScan->activeFetches;
    if (!batch.succeeded) {
        if (batch.error.isEmpty()) batch.error = QStringLiteral("Provider data could not be loaded.");
        m_newsScan->errors.push_back({{QStringLiteral("source"), batch.source},
                                      {QStringLiteral("sourceId"), batch.sourceId},
                                      {QStringLiteral("error"), batch.error}});
    }
    m_newsScan->completed.push_back(std::move(batch));
    QMetaObject::invokeMethod(this, [this, generation] {
        if (m_newsScan && m_newsScan->generation == generation) dispatchNewsFetches();
    }, Qt::QueuedConnection);
}

void FavoritesController::finishNewsScanIfDrained()
{
    if (!m_newsScan || m_newsScan->nextIndex < m_newsScan->waiting.size() ||
        m_newsScan->activeFetches != 0 || m_newsCommitOperation != 0) return;

    QJsonArray errors;
    for (const QVariantMap &row : std::as_const(m_newsScan->errors)) {
        errors.push_back(QJsonObject{{QStringLiteral("source"), row.value(QStringLiteral("source")).toString()},
                                    {QStringLiteral("source_id"), row.value(QStringLiteral("sourceId")).toString()},
                                    {QStringLiteral("error"), row.value(QStringLiteral("error")).toString()}});
    }
    storage::FavoriteNewsScanCommit commit;
    commit.scanStartedAt = m_newsScan->scanStartedAt;
    commit.errorsJson = QString::fromUtf8(QJsonDocument(errors).toJson(QJsonDocument::Compact));
    commit.sources = std::move(m_newsScan->completed);
    Pending pending;
    pending.kind = PendingKind::NewsCommit;
    pending.scanGeneration = m_newsScan->generation;
    const quint64 generation = pending.scanGeneration;
    const quint64 commitOperation = submitStorage(pending,
        services::FavoritesService::commitNewsScan(std::move(commit)),
        QStringLiteral("favorite-news-commit"));
    m_newsCommitOperation = commitOperation && m_pending.contains(commitOperation)
        ? commitOperation : 0;
    if (!m_newsCommitOperation && m_newsScan && m_newsScan->generation == generation) {
        m_newsScan.reset();
        m_newsScanning = false;
        m_newsScanError = QStringLiteral("Favorite updates could not be saved.");
        emit stateChanged();
        emit newsScanFinished(m_newsScanError, false);
    }
}

void FavoritesController::cancelNewsScan()
{
    if (!m_newsScan) return;
    const quint64 generation = m_newsScan->generation;
    const auto ids = m_pending.keys();
    for (quint64 id : ids) {
        const auto it = m_pending.constFind(id);
        if (it == m_pending.cend() || it->scanGeneration != generation) continue;
        cancelPending(id);
    }
    m_newsPrepareOperation = 0;
    m_newsCommitOperation = 0;
    m_newsScan.reset();
    m_newsScanning = false;
    emit stateChanged();
}

void FavoritesController::handleNewsPlan(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    m_newsPrepareOperation = 0;
    if (!m_newsScan || pending.scanGeneration != m_newsScan->generation) return;
    if (error.isError()) {
        m_newsScan.reset();
        m_newsScanning = false;
        m_newsScanPartial = false;
        m_newsScanError = error.userMessage();
        emit stateChanged();
        emit newsScanFinished(m_newsScanError, false);
        return;
    }
    m_newsScan->scanStartedAt = values.value(QStringLiteral("scanStartedAt")).toString();
    for (const QVariant &value : values.value(QStringLiteral("sources")).toList())
        m_newsScan->waiting.push_back(value.toMap());
    dispatchNewsFetches();
}

void FavoritesController::handleNewsCommit(const Pending &pending, domain::AppError error)
{
    m_newsCommitOperation = 0;
    if (!m_newsScan || pending.scanGeneration != m_newsScan->generation) return;
    const bool partial = !m_newsScan->errors.isEmpty();
    QString partialMessage;
    if (partial) {
        QStringList details;
        for (const QVariantMap &row : std::as_const(m_newsScan->errors)) {
            if (details.size() == 2) break;
            details.push_back(QStringLiteral("%1: %2").arg(
                row.value(QStringLiteral("sourceId")).toString(),
                row.value(QStringLiteral("error")).toString()));
        }
        const int extra = m_newsScan->errors.size() - details.size();
        partialMessage = QStringLiteral("Some favorite channels could not be refreshed (%1%2).")
            .arg(details.join(QStringLiteral("; ")),
                 extra > 0 ? QStringLiteral(" and %1 more").arg(extra) : QString());
    }
    const QString scanError = error.isError()
        ? error.userMessage()
        : partialMessage;
    m_newsScan.reset();
    m_newsScanning = false;
    m_newsScanPartial = partial;
    m_newsScanError = scanError;
    emit stateChanged();
    if (!error.isError()) emit newsChanged();
    emit newsScanFinished(scanError, partial);
}

void FavoritesController::handleNewsResponse(Pending pending, const QByteArray &body, domain::AppError error)
{
    if (error.isError()) {
        auto batch = newsBatchFromPlan(pending.sourcePlan);
        batch.error = error.userMessage();
        completeNewsFetch(std::move(batch), pending.sourcePlan, pending.scanGeneration);
        return;
    }
    pending.kind = PendingKind::NewsParse;
    if (!submitParse(pending, body)) {
        auto batch = newsBatchFromPlan(pending.sourcePlan);
        batch.error = QStringLiteral("Provider data could not be parsed.");
        completeNewsFetch(std::move(batch), pending.sourcePlan, pending.scanGeneration);
    }
}

void FavoritesController::handleNewsContent(const Pending &pending, const QVariantMap &values,
    domain::AppError error)
{
    auto batch = newsBatchFromPlan(pending.sourcePlan);
    if (error.isError()) {
        batch.error = error.userMessage();
    } else {
        batch.succeeded = true;
        const QString discoveredAt = m_newsScan ? m_newsScan->scanStartedAt : QString();
        for (const QVariant &value : values.value(QStringLiteral("items")).toList()) {
            const QVariantMap item = value.toMap();
            const QString timestamp = item.value(QStringLiteral("publishedAt")).toString();
            if (!validTimestamp(timestamp) || item.value(QStringLiteral("itemId")).toString().isEmpty()) continue;
            if (batch.source == QStringLiteral("telegram") &&
                item.value(QStringLiteral("externalUrl")).toString().isEmpty()) continue;
            batch.items.push_back(services::FavoritesService::newsItemFromMap(
                batch.source, batch.sourceId, item, discoveredAt));
        }
    }
    completeNewsFetch(std::move(batch), pending.sourcePlan, pending.scanGeneration);
}

} // namespace something::controllers
