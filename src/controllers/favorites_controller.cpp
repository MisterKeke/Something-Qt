#include "favorites_controller.h"

#include "../domain/favorite_rules.h"
#include "../services/favorites_service.h"

#include <QDesktopServices>
#include <QThread>
#include <QStringList>

#include <algorithm>
#include <utility>

namespace something::controllers {

FavoritesController::FavoritesController(application::ApplicationServiceGraph *graph,
                                         const domain::Clock *clock,
                                         providers::ProviderImageProvider *images,
                                         QObject *parent)
    : QObject(parent)
    , m_graph(graph)
    , m_clock(clock)
    , m_images(images)
    , m_telegramPosts(this)
    , m_youTubeVideos(this)
    , m_telegramFavorites(this)
    , m_youTubeFavorites(this)
    , m_telegramCategories(this)
    , m_youTubeCategories(this)
{
    Q_ASSERT(m_graph && m_clock && m_images);
    Q_ASSERT(QThread::currentThread() == thread());
    connect(m_graph, &application::ApplicationServiceGraph::storageOperationFinished,
            this, &FavoritesController::onStorageFinished);
    connect(m_graph, &application::ApplicationServiceGraph::httpsFinished,
            this, &FavoritesController::onHttpsFinished);
    connect(m_graph, &application::ApplicationServiceGraph::expensiveValueJobFinished,
            this, &FavoritesController::onValueJobFinished);
    connect(&m_graph->lifecycle(), &application::ApplicationLifecycle::stateChanged,
            this, [this] { onLifecycleChanged(m_graph->lifecycle().state()); });
    onLifecycleChanged(m_graph->lifecycle().state());
}

void FavoritesController::onLifecycleChanged(application::ApplicationLifecycle::State state)
{
    if (state == application::ApplicationLifecycle::State::Running) {
        loadSnapshot(QStringLiteral("telegram"));
        loadSnapshot(QStringLiteral("youtube"));
        if (!m_openScanStarted) {
            m_openScanStarted = true;
            startNewsScan(true);
        }
    } else if (state == application::ApplicationLifecycle::State::ShuttingDown ||
               state == application::ApplicationLifecycle::State::Failed ||
               state == application::ApplicationLifecycle::State::Stopped) {
        cancelNewsScan();
        const auto ids = m_pending.keys();
        for (quint64 id : ids) cancelPending(id);
        m_telegramLoading = false;
        m_youTubeLoading = false;
        m_favoritesLoading = false;
        m_mutationBusy = false;
        m_waitingMediaRequests.clear();
        m_activeMediaRequests = 0;
        emit telegramStateChanged();
        emit youTubeStateChanged();
        emit stateChanged();
    }
}

models::ProviderItemsModel *FavoritesController::contentModel(const QString &source)
{
    return source == QStringLiteral("telegram") ? &m_telegramPosts : &m_youTubeVideos;
}

models::FavoriteChannelsModel *FavoritesController::favoriteModel(const QString &source)
{
    return source == QStringLiteral("telegram") ? &m_telegramFavorites : &m_youTubeFavorites;
}

models::FavoriteCategoriesModel *FavoritesController::categoryModel(const QString &source)
{
    return source == QStringLiteral("telegram") ? &m_telegramCategories : &m_youTubeCategories;
}

void FavoritesController::setSource(QString source)
{
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty() || source == m_activeSource) return;
    m_activeSource = source;
    emit activeSourceChanged();
    loadSnapshot(source);
}

quint64 FavoritesController::submitStorage(Pending pending, storage::StorageCommand command,
                                           QString freshnessKey)
{
    const auto operation = m_graph->beginOperation(QStringLiteral("favorite feature storage"),
                                                    std::move(freshnessKey));
    if (!operation.isValid()) return 0;
    const quint64 id = operation.id.value;
    m_pending.insert(id, std::move(pending));
    if (!m_graph->submitStorage(operation, std::move(command)) && m_pending.contains(id))
        m_pending.remove(id);
    return id;
}

quint64 FavoritesController::submitNetwork(Pending pending,
                                           providers::ProviderRequest request,
                                           QString freshnessKey)
{
    const auto operation = m_graph->beginOperation(QStringLiteral("favorite provider request"),
                                                    std::move(freshnessKey));
    if (!operation.isValid()) return 0;
    const quint64 id = operation.id.value;
    m_pending.insert(id, std::move(pending));
    if (!m_graph->requestHttps(operation, std::move(request)) && m_pending.contains(id))
        m_pending.remove(id);
    return id;
}

quint64 FavoritesController::submitParse(Pending pending, QByteArray body,
                                         QString freshnessKey)
{
    const auto operation = m_graph->beginOperation(QStringLiteral("parse favorite provider data"),
                                                    std::move(freshnessKey));
    if (!operation.isValid()) return 0;
    const quint64 id = operation.id.value;
    m_pending.insert(id, pending);
    const bool submitted = m_graph->submitExpensiveValue(operation,
        [pending = std::move(pending), body = std::move(body)]
        (const application::CancellationToken &cancellation) {
            services::BoundedWorkerPool::ValueResult result;
            if (cancellation.isCancellationRequested()) {
                result.error = domain::AppError::cancelled();
                return result;
            }

            if (pending.kind == PendingKind::MediaDecode) return decodeMediaResponse(body);
            return parseChannelContent(pending, body, cancellation);
        });
    if (!submitted && m_pending.contains(id)) m_pending.remove(id);
    return id;
}

void FavoritesController::loadSnapshot(const QString &source, bool preserveMutationError)
{
    if (m_graph->lifecycle().state() != application::ApplicationLifecycle::State::Running) return;
    if (m_snapshotOperations.value(source) != 0) {
        cancelPending(m_snapshotOperations.value(source));
        m_snapshotOperations.remove(source);
    }
    m_favoritesLoading = true;
    if (!preserveMutationError) m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Snapshot;
    pending.source = source;
    pending.preserveMutationError = preserveMutationError;
    const quint64 id = submitStorage(pending, services::FavoritesService::loadSourceSnapshot(source),
                                    QStringLiteral("favorite-snapshot:") + source);
    if (id && m_pending.contains(id)) m_snapshotOperations.insert(source, id);
}

void FavoritesController::cancelPending(quint64 id)
{
    if (id == 0) return;
    m_pending.remove(id);
    m_graph->cancelOperation({id});
}

void FavoritesController::setMutationFailure(domain::AppError error)
{
    m_mutationError = error.userMessage();
    if (m_mutationError.isEmpty() && error.category() != domain::ErrorCategory::Cancelled)
        m_mutationError = QStringLiteral("The favorite change could not be saved.");
    m_mutationBusy = false;
    emit stateChanged();
}

void FavoritesController::addFavorite(QString source, QString categoryId,
                                      QString newCategoryName, QString newCategoryColor)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty()) return;
    QString sourceId;
    QString label;
    if (source == QStringLiteral("telegram")) {
        sourceId = domain::normalizeTelegramChannel(m_telegramChannel);
        label = sourceId;
    } else {
        sourceId = domain::normalizeYouTubeReference(m_youTubeChannelId);
        if (sourceId.isEmpty()) {
            bool isId = false;
            sourceId = domain::normalizeYouTubeReference(m_youTubeChannel, &isId);
            if (!isId) sourceId.clear();
        }
        bool isId = false;
        label = domain::normalizeYouTubeReference(m_youTubeChannel, &isId);
        if (isId) label.clear();
    }
    if (sourceId.isEmpty()) {
        setMutationFailure(domain::AppError(domain::ErrorCategory::Validation));
        return;
    }
    bool categoryOk = false;
    const qint64 selectedCategory = categoryId.toLongLong(&categoryOk);
    const QString normalizedName = newCategoryName.trimmed();
    if (!normalizedName.isEmpty()) {
        if (domain::normalizeFavoriteCategoryColor(newCategoryColor).isEmpty() &&
            !newCategoryColor.trimmed().isEmpty()) {
            setMutationFailure(domain::AppError(domain::ErrorCategory::Validation));
            return;
        }
        m_mutationBusy = true;
        m_mutationError.clear();
        emit stateChanged();
        Pending pending;
        pending.kind = PendingKind::AddFavoriteCategory;
        pending.source = source;
        pending.channelId = sourceId;
        pending.reference = label;
        const quint64 id = submitStorage(pending,
            services::FavoritesService::createCategory(source, normalizedName, newCategoryColor));
        if (!id || !m_pending.contains(id))
            setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
        return;
    }
    if (categoryId != QStringLiteral("uncategorized") && (!categoryOk || selectedCategory <= 0)) {
        setMutationFailure(domain::AppError(domain::ErrorCategory::Validation));
        return;
    }
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::FavoriteAdd;
    pending.source = source;
    pending.channelId = sourceId;
    pending.reference = label;
    pending.categoryId = categoryId == QStringLiteral("uncategorized") ? 0 : selectedCategory;
    const quint64 id = submitStorage(pending,
        services::FavoritesService::addFavorite(source, sourceId, label));
    if (!id || !m_pending.contains(id))
        setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::removeFavorite(QString source, QString sourceId)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty()) return;
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 id = submitStorage(pending,
        services::FavoritesService::removeFavorite(source, std::move(sourceId)));
    if (!id) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::assignFavoriteCategory(QString source, QString sourceId,
                                                 QString categoryId)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    bool ok = false;
    const qint64 category = categoryId.toLongLong(&ok);
    const bool uncategorized = categoryId == QStringLiteral("uncategorized");
    if (source.isEmpty() || (!uncategorized && (!ok || category <= 0))) return;
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 id = submitStorage(pending,
        services::FavoritesService::assignFavoriteCategory(source, std::move(sourceId),
                                                           uncategorized ? 0 : category));
    if (!id) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::createCategory(QString source, QString name, QString color)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty()) return;
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 id = submitStorage(pending,
        services::FavoritesService::createCategory(source, std::move(name), std::move(color)));
    if (!id) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::updateCategory(QString source, qint64 id,
                                         QString name, QString color)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty()) return;
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 operationId = submitStorage(pending,
        services::FavoritesService::updateCategory(id, source, std::move(name), std::move(color)));
    if (!operationId) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::moveCategory(QString source, qint64 id, int direction)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    if (source.isEmpty() || (direction != -1 && direction != 1)) return;
    const auto categories = categoryModel(source);
    QVector<qint64> ids;
    ids.reserve(categories->count());
    int index = -1;
    for (int row = 0; row < categories->count(); ++row) {
        const qint64 value = categories->rowAt(row).value(QStringLiteral("id")).toLongLong();
        if (value == id) index = row;
        ids.push_back(value);
    }
    const int nextIndex = index + direction;
    if (index < 0 || nextIndex < 0 || nextIndex >= ids.size()) return;
    std::swap(ids[index], ids[nextIndex]);
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 operationId = submitStorage(pending,
        services::FavoritesService::reorderCategories(source, std::move(ids)));
    if (!operationId) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::deleteCategory(QString source, qint64 id, QString mode,
                                         QString targetCategoryId)
{
    if (m_mutationBusy) return;
    source = domain::normalizeFavoriteSource(std::move(source));
    bool targetOk = false;
    const qint64 target = targetCategoryId.toLongLong(&targetOk);
    if (source.isEmpty() || (mode == QStringLiteral("move") && (!targetOk || target <= 0))) return;
    m_mutationBusy = true;
    m_mutationError.clear();
    emit stateChanged();
    Pending pending;
    pending.kind = PendingKind::Mutation;
    pending.source = source;
    const quint64 operationId = submitStorage(pending,
        services::FavoritesService::deleteCategory(id, std::move(mode), targetOk ? target : 0));
    if (!operationId) setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
}

void FavoritesController::refreshNews()
{
    if (m_newsScanning) return;
    startNewsScan(false);
}

void FavoritesController::openExternal(QString source, QString rawUrl)
{
    const QUrl url(rawUrl, QUrl::StrictMode);
    m_externalOpenError.clear();
    if (!domain::isAllowedExternalFavoriteUrl(source, url) || !QDesktopServices::openUrl(url)) {
        m_externalOpenError = QStringLiteral("This provider link could not be opened.");
        emit externalOpenFailed(QStringLiteral("This provider link could not be opened."));
    }
    emit stateChanged();
}

void FavoritesController::onStorageFinished(quint64 operationId,
                                            const QVariantMap &values,
                                            domain::AppError error)
{
    auto it = m_pending.find(operationId);
    if (it == m_pending.end()) return;
    const Pending pending = it.value();
    m_pending.erase(it);

    if (pending.kind == PendingKind::Snapshot) {
        if (m_snapshotOperations.value(pending.source) == operationId)
            m_snapshotOperations.remove(pending.source);
        m_favoritesLoading = !m_snapshotOperations.isEmpty();
        if (error.isError()) {
            m_mutationError = error.userMessage();
        } else if (!error.isCancelled()) {
            QVariantList categories = values.value(QStringLiteral("categories")).toList();
            QVariantList favorites = values.value(QStringLiteral("favorites")).toList();
            categoryModel(pending.source)->replace(std::move(categories));
            favoriteModel(pending.source)->replace(std::move(favorites));
            if (!pending.preserveMutationError) m_mutationError.clear();
        }
        emit stateChanged();
        return;
    }

    if (pending.kind == PendingKind::NewsPrepare) {
        handleNewsPlan(pending, values, error);
        return;
    }

    if (pending.kind == PendingKind::NewsCommit) {
        handleNewsCommit(pending, error);
        return;
    }

    if (pending.kind == PendingKind::AddFavoriteCategory) {
        if (error.isError()) {
            setMutationFailure(error);
            return;
        }
        const qint64 categoryId = values.value(QStringLiteral("category")).toMap()
                                      .value(QStringLiteral("id")).toLongLong();
        if (categoryId <= 0) {
            setMutationFailure(domain::AppError(domain::ErrorCategory::Internal));
            return;
        }
        Pending add;
        add.kind = PendingKind::FavoriteAdd;
        add.source = pending.source;
        add.channelId = pending.channelId;
        add.reference = pending.reference;
        add.categoryId = categoryId;
        const quint64 next = submitStorage(add,
            services::FavoritesService::addFavorite(pending.source, pending.channelId,
                                                      pending.reference));
        if (!next || !m_pending.contains(next)) {
            setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
            loadSnapshot(pending.source, true);
        }
        return;
    }

    if (pending.kind == PendingKind::FavoriteAdd) {
        if (error.isError()) {
            setMutationFailure(error);
            if (pending.categoryId > 0) loadSnapshot(pending.source, true);
            return;
        }
        if (pending.categoryId > 0) {
            Pending assignment;
            assignment.kind = PendingKind::FavoriteAssignment;
            assignment.source = pending.source;
            assignment.channelId = pending.channelId;
            assignment.reference = pending.reference;
            const quint64 next = submitStorage(assignment,
                services::FavoritesService::assignFavoriteCategory(pending.source, pending.channelId,
                                                                   pending.categoryId));
            if (!next || !m_pending.contains(next)) {
                setMutationFailure(domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
                loadSnapshot(pending.source, true);
            }
            return;
        }
        m_mutationBusy = false;
        m_mutationError.clear();
        emit stateChanged();
        loadSnapshot(pending.source);
        return;
    }

    if (pending.kind == PendingKind::FavoriteAssignment) {
        if (error.isError()) {
            setMutationFailure(error);
            loadSnapshot(pending.source, true);
            return;
        }
        m_mutationBusy = false;
        m_mutationError.clear();
        emit stateChanged();
        loadSnapshot(pending.source);
        return;
    }

    if (pending.kind == PendingKind::Mutation) {
        if (error.isError()) {
            setMutationFailure(error);
            return;
        }
        m_mutationBusy = false;
        m_mutationError.clear();
        emit stateChanged();
        loadSnapshot(pending.source);
    }
}

void FavoritesController::onHttpsFinished(quint64 operationId,
                                          const QByteArray &body,
                                          domain::AppError error)
{
    auto it = m_pending.find(operationId);
    if (it == m_pending.end()) return;
    Pending pending = it.value();
    m_pending.erase(it);
    releaseMediaRequestSlot(pending.kind == PendingKind::MediaRequest);
    if (m_channelOperations.value(pending.source) == operationId)
        m_channelOperations.remove(pending.source);

    if (pending.kind == PendingKind::ChannelRequest) {
        handleChannelResponse(std::move(pending), body, error);
        return;
    }

    if (pending.kind == PendingKind::NewsRequest) {
        handleNewsResponse(std::move(pending), body, error);
        return;
    }

    if (pending.kind == PendingKind::MediaRequest) {
        handleMediaResponse(std::move(pending), body, error);
        return;
    }
}

void FavoritesController::onValueJobFinished(quint64 operationId,
                                              const QVariantMap &values,
                                              domain::AppError error)
{
    auto it = m_pending.find(operationId);
    if (it == m_pending.end()) return;
    Pending pending = it.value();
    m_pending.erase(it);
    if (m_channelOperations.value(pending.source) == operationId)
        m_channelOperations.remove(pending.source);

    if (pending.kind == PendingKind::ChannelParse) {
        handleChannelContent(pending, values, error);
        return;
    }

    if (pending.kind == PendingKind::NewsParse) {
        handleNewsContent(pending, values, error);
        return;
    }

    if (pending.kind == PendingKind::MediaDecode && !error.isError()) {
        publishMedia(pending, values);
    }
}

} // namespace something::controllers



