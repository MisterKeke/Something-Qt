#include "application_command_service.h"

#include "task_service.h"
#include "../application/route_catalog.h"
#include "../domain/clock.h"
#include "../application/application_lifecycle.h"
#include "../application/operation_coordinator.h"

#include <QSet>
#include <QDate>
#include <QUuid>
#include <utility>

namespace something::services {
namespace {

QString errorCodeFor(domain::ErrorCategory category)
{
    using domain::ErrorCategory;
    switch (category) {
    case ErrorCategory::Validation: return QStringLiteral("validation");
    case ErrorCategory::NotFound: return QStringLiteral("not-found");
    case ErrorCategory::Conflict: return QStringLiteral("conflict");
    case ErrorCategory::Cancelled: return QStringLiteral("cancelled");
    case ErrorCategory::Busy: return QStringLiteral("busy");
    case ErrorCategory::CapabilityUnavailable: return QStringLiteral("unavailable");
    case ErrorCategory::Startup: return QStringLiteral("starting");
    case ErrorCategory::Storage: return QStringLiteral("storage");
    case ErrorCategory::None: return {};
    default: return QStringLiteral("operation-failed");
    }
}

} // namespace

ApplicationCommandService::ApplicationCommandService(
    application::ApplicationServiceGraph *graph, QObject *parent)
    : QObject(parent), m_graph(graph)
{
    Q_ASSERT(m_graph);
    qRegisterMetaType<ConsoleRequestResult>();
    connect(m_graph, &application::ApplicationServiceGraph::storageOperationFinished,
            this, &ApplicationCommandService::onStorageFinished);
    connect(&m_graph->operations(), &application::OperationCoordinator::operationFinished,
            this, &ApplicationCommandService::onOperationFinished);
    registerBuiltins();
}

void ApplicationCommandService::setSnapshotProvider(QString name,
                                                    std::function<QVariantMap()> provider)
{
    if (provider) m_snapshotProviders.insert(std::move(name), std::move(provider));
}

void ApplicationCommandService::setMutationWorkflow(ApplicationMutationWorkflow *workflow)
{
    m_mutations = workflow;
    if (!m_mutations) return;
    connect(m_mutations, &ApplicationMutationWorkflow::requestFinished,
            this, &ApplicationCommandService::onMutationFinished);
}

void ApplicationCommandService::onMutationFinished(const MutationResult &mutation)
{
    if (!m_mutationRequests.remove(mutation.requestId)) return;
    ConsoleRequestResult result = makeResult(mutation.requestId, mutation.state,
                                              m_mutationCommands.take(mutation.requestId));
    result.accepted = true;
    result.message = mutation.message;
    result.data = mutation.data;
    if (!mutation.errorCode.isEmpty()) result.data.insert(QStringLiteral("errorCode"), mutation.errorCode);
    if (mutation.state == QStringLiteral("cancelled")) emit requestCancelled(result);
    else emit requestFinished(result);
}

ConsoleRequestResult ApplicationCommandService::makeResult(QString id, QString state,
                                                             QString command) const
{
    ConsoleRequestResult result;
    result.requestId = id;
    result.state = std::move(state);
    result.command = std::move(command);
    return result;
}

QString ApplicationCommandService::submit(const QString &input)
{
    const QString requestId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    auto reject = [this, requestId](QString command, QString message, QString errorCode = QString()) {
        auto result = makeResult(requestId, QStringLiteral("rejected"), std::move(command));
        result.message = std::move(message);
        if (!errorCode.isEmpty()) result.data.insert(QStringLiteral("errorCode"), std::move(errorCode));
        emit requestRejected(result);
        return requestId;
    };
    const auto parsed = application::CommandParser::parse(input);
    if (!parsed.succeeded()) return reject({}, parsed.error, QStringLiteral("syntax"));
    if (parsed.tokens.isEmpty()) return reject({}, QStringLiteral("Enter a command."),
                                               QStringLiteral("validation"));
    const QString commandName = parsed.tokens.constFirst();
    const auto *definition = m_registry.find(commandName);
    if (!definition) return reject(commandName,
        QStringLiteral("Unknown command. Use 'help' to list registered commands."),
        QStringLiteral("unknown-command"));
    const QStringList arguments = parsed.tokens.mid(1);
    const QString validationError = m_registry.validate(*definition, arguments);
    if (!validationError.isEmpty()) return reject(commandName, validationError, QStringLiteral("validation"));

    const bool queryCommand = commandName != QStringLiteral("help")
        && commandName != QStringLiteral("status") && commandName != QStringLiteral("page")
        && commandName != QStringLiteral("run");
    const bool mutationCommand = (commandName == QStringLiteral("task")
                                  && !arguments.isEmpty()
                                  && (arguments.first() == QStringLiteral("add")
                                      || arguments.first() == QStringLiteral("complete")))
        || (commandName == QStringLiteral("settings") && arguments.size() == 2
            && arguments.first() == QStringLiteral("week-start"));
    if (queryCommand && !mutationCommand) {
        const QString unavailable = queryAvailabilityError();
        if (!unavailable.isEmpty()) {
            QString code = QStringLiteral("unavailable");
            if (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Starting)
                code = QStringLiteral("starting");
            else if (m_graph->isProfileMaintenance()) code = QStringLiteral("maintenance");
            else if (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::ShuttingDown
                     || m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Stopped)
                code = QStringLiteral("shutdown");
            return reject(commandName, unavailable, std::move(code));
        }
    } else if (!mutationCommand && (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::ShuttingDown
               || m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Stopped)) {
        return reject(commandName, QStringLiteral("The application is shutting down."),
                      QStringLiteral("shutdown"));
    }

    const application::CommandExecution execution = definition->handler(arguments);
    const QString mutationKind = execution.data.value(QStringLiteral("mutationKind")).toString();
    if (!mutationKind.isEmpty()) {
        if (!m_mutations) return reject(commandName, QStringLiteral("Application mutations are unavailable."),
                                        QStringLiteral("unavailable"));
        if (m_pending.size() + m_mutationRequests.size() >= MaximumPendingRequests)
            return reject(commandName, QStringLiteral("Console is busy; try again when a request finishes."),
                          QStringLiteral("busy"));
        m_mutationRequests.insert(requestId);
        m_mutationCommands.insert(requestId, commandName);
        const QVariantMap pendingData = execution.data;
        const auto admitted = [this, requestId, commandName, pendingData] {
            ConsoleRequestResult pending = makeResult(requestId, QStringLiteral("pending"), commandName);
            pending.accepted = true;
            pending.data = pendingData;
            emit requestAccepted(pending);
            emit requestPending(pending);
        };
        MutationAdmission admission;
        if (mutationKind == QStringLiteral("task-add")) {
            storage::TaskInput input;
            input.title = execution.data.value(QStringLiteral("title")).toString();
            input.dueDate = execution.data.value(QStringLiteral("dueDate")).toString();
            input.priority = execution.data.value(QStringLiteral("priority")).toString();
            admission = m_mutations->addTask(requestId, std::move(input), admitted);
        } else if (mutationKind == QStringLiteral("task-complete")) {
            admission = m_mutations->completeTask(requestId,
                execution.data.value(QStringLiteral("taskId")).toLongLong(),
                execution.data.value(QStringLiteral("revision")).toLongLong(), true, admitted);
        } else if (mutationKind == QStringLiteral("week-start")) {
            admission = m_mutations->setWeekStart(requestId,
                execution.data.value(QStringLiteral("weekStart")).toInt(), admitted);
        } else {
            admission = {false, QStringLiteral("unavailable"), QStringLiteral("Mutation is not supported.")};
        }
        if (!admission.accepted) {
            m_mutationRequests.remove(requestId);
            m_mutationCommands.remove(requestId);
            return reject(commandName, admission.message, admission.errorCode);
        }
        return requestId;
    }
    if (!execution.storageCommand && (execution.data.contains(QStringLiteral("openRoute"))
                                     || execution.data.value(QStringLiteral("openFullWindow")).toBool())) {
        ConsoleRequestResult accepted = makeResult(requestId, QStringLiteral("succeeded"), commandName);
        accepted.accepted = true;
        emit requestAccepted(accepted);
        if (execution.data.value(QStringLiteral("openFullWindow")).toBool())
            emit fullWindowRequested();
        else
            emit routeRequested(execution.data.value(QStringLiteral("openRoute")).toString());
        accepted.data = execution.data;
        emit requestFinished(accepted);
        return requestId;
    }
    ConsoleRequestResult accepted = makeResult(requestId,
        execution.storageCommand ? QStringLiteral("pending") : QStringLiteral("succeeded"), commandName);
    accepted.accepted = true;
    accepted.data = execution.data;
    if (!execution.storageCommand) {
        emit requestAccepted(accepted);
        emit requestFinished(accepted);
        return requestId;
    }
    if (m_pending.size() + m_mutationRequests.size() >= MaximumPendingRequests)
        return reject(commandName, QStringLiteral("Console is busy; try again when a request finishes."),
                      QStringLiteral("busy"));

    const auto operation = m_graph->beginOperation(QStringLiteral("console: ") + commandName);
    if (!operation.isValid()) {
        QString reason = availabilityError();
        if (reason.isEmpty()) reason = QStringLiteral("The application could not accept this request.");
        QString code = QStringLiteral("busy");
        if (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Starting)
            code = QStringLiteral("starting");
        else if (m_graph->isProfileMaintenance()) code = QStringLiteral("maintenance");
        else if (m_graph->lifecycle().state() == application::ApplicationLifecycle::State::ShuttingDown
                 || m_graph->lifecycle().state() == application::ApplicationLifecycle::State::Stopped)
            code = QStringLiteral("shutdown");
        else if (!m_graph->capabilities().isAvailable(QStringLiteral("local-storage")))
            code = QStringLiteral("unavailable");
        return reject(commandName, std::move(reason), std::move(code));
    }
    PendingRequest pending;
    pending.result = accepted;
    pending.operationId = operation.id.value;
    m_pending.insert(requestId, pending);
    m_requestByOperation.insert(operation.id.value, requestId);
    emit requestAccepted(accepted);
    emit requestPending(accepted);
    m_graph->submitStorage(operation, execution.storageCommand);
    return requestId;
}

QString ApplicationCommandService::availabilityError() const
{
    return queryAvailabilityError();
}

QString ApplicationCommandService::queryAvailabilityError() const
{
    using State = application::ApplicationLifecycle::State;
    const State state = m_graph->lifecycle().state();
    if (state == State::Starting) return QStringLiteral("Application startup is still in progress.");
    if (state == State::Failed) return QStringLiteral("Application startup failed; application data is unavailable.");
    if (state == State::ShuttingDown || state == State::Stopped)
        return QStringLiteral("The application is shutting down.");
    if (m_graph->isProfileMaintenance()) return QStringLiteral("Read commands are unavailable during profile maintenance.");
    if (!m_graph->capabilities().isAvailable(QStringLiteral("local-storage")))
        return QStringLiteral("Local application data is unavailable.");
    return {};
}

bool ApplicationCommandService::cancel(const QString &requestId)
{
    if (m_mutationRequests.contains(requestId) && m_mutations)
        return m_mutations->cancel(requestId);
    const auto it = m_pending.constFind(requestId);
    if (it == m_pending.cend() || it->finalEmitted) return false;
    return m_graph->cancelOperation({it->operationId});
}

void ApplicationCommandService::finish(const QString &id, QString state, QString message,
                                       QVariantMap data)
{
    auto it = m_pending.find(id);
    if (it == m_pending.end() || it->finalEmitted) return;
    it->finalEmitted = true;
    ConsoleRequestResult result = it->result;
    result.state = std::move(state);
    result.message = std::move(message);
    result.data = std::move(data);
    m_requestByOperation.remove(it->operationId);
    m_pending.erase(it);
    if (result.state == QStringLiteral("cancelled")) emit requestCancelled(result);
    else emit requestFinished(result);
}

void ApplicationCommandService::onStorageFinished(quint64 operationId,
                                                   const QVariantMap &values,
                                                   domain::AppError error)
{
    const auto requestIt = m_requestByOperation.constFind(operationId);
    if (requestIt == m_requestByOperation.cend()) return;
    const QString requestId = requestIt.value();
    const auto pending = m_pending.constFind(requestId);
    if (pending == m_pending.cend()) return;
    if (error.isCancelled()) {
        finish(requestId, QStringLiteral("cancelled"), QStringLiteral("Request cancelled."),
               {{QStringLiteral("errorCode"), QStringLiteral("cancelled")}});
        return;
    }
    if (error.isError()) {
        finish(requestId, QStringLiteral("failed"), error.userMessage(),
               {{QStringLiteral("errorCode"), errorCodeFor(error.category())}});
        return;
    }
    QVariantMap data = pending->result.data;
    const QString resultShape = data.take(QStringLiteral("resultShape")).toString();
    const int page = qMax(1, data.value(QStringLiteral("page")).toInt());
    const int pageSize = qMax(1, data.value(QStringLiteral("pageSize")).toInt());
    auto pageList = [page, pageSize](QVariantList rows, bool hasMore) {
        const int start = (page - 1) * pageSize;
        QVariantList selected;
        for (int i = start; i < rows.size() && selected.size() < pageSize; ++i)
            selected.push_back(rows.at(i));
        const bool more = hasMore || start + selected.size() < rows.size();
        return QVariantMap{{QStringLiteral("items"), selected},
                           {QStringLiteral("page"), page},
                           {QStringLiteral("pageSize"), pageSize},
                           {QStringLiteral("total"), rows.size()},
                           {QStringLiteral("truncated"), more},
                           {QStringLiteral("hasMore"), more}};
    };
    auto sanitizeApplications = [](QVariantList rows) {
        for (QVariant &value : rows) {
            QVariantMap row = value.toMap();
            row.remove(QStringLiteral("executablePath"));
            value = row;
        }
        return rows;
    };
    if (resultShape == QStringLiteral("task-show")) {
        data.insert(QStringLiteral("task"), values.value(QStringLiteral("task")));
        data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
    } else if (resultShape == QStringLiteral("task-list")) {
        data.insert(QStringLiteral("tasks"), values.value(QStringLiteral("tasks")));
        data.insert(QStringLiteral("hasMore"), values.value(QStringLiteral("hasMore")));
        data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
    } else if (resultShape == QStringLiteral("calendar-tasks")) {
        const QVariantList rows = values.value(QStringLiteral("tasks")).toList();
        const bool more = values.value(QStringLiteral("hasMore")).toBool();
        data.insert(QStringLiteral("tasks"), rows);
        data.insert(QStringLiteral("hasMore"), more);
        data.insert(QStringLiteral("truncated"), more);
        data.insert(QStringLiteral("totalKnown"), !more);
        data.insert(QStringLiteral("total"), (page - 1) * pageSize + rows.size());
    } else if (resultShape == QStringLiteral("dashboard-today")) {
        data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
        for (const QString &key : {QStringLiteral("dueToday"), QStringLiteral("overdue"), QStringLiteral("undated")}) {
            const QVariantList rows = values.value(key).toList();
            QVariantMap pageData = pageList(rows, rows.size() >= 200);
            pageData.insert(QStringLiteral("sourceLimit"), 200);
            pageData.insert(QStringLiteral("totalKnown"), rows.size() < 200);
            data.insert(key, pageData);
        }
        data.insert(QStringLiteral("todayDate"), values.value(QStringLiteral("todayDate")));
    } else if (resultShape == QStringLiteral("dashboard-week")) {
        data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
        for (const QString &key : {QStringLiteral("items"), QStringLiteral("overdue"), QStringLiteral("undated")}) {
            const QVariantList rows = values.value(key).toList();
            QVariantMap pageData = pageList(rows, rows.size() >= 200);
            pageData.insert(QStringLiteral("sourceLimit"), 200);
            pageData.insert(QStringLiteral("totalKnown"), rows.size() < 200);
            data.insert(key, pageData);
        }
        data.insert(QStringLiteral("fromDate"), values.value(QStringLiteral("fromDate")));
        data.insert(QStringLiteral("throughDate"), values.value(QStringLiteral("throughDate")));
        data.insert(QStringLiteral("weekStart"), values.value(QStringLiteral("weekStart")));
    } else {
        QString listKey = resultShape;
        if (resultShape == QStringLiteral("favorites")) listKey = QStringLiteral("favorites");
        QVariantList rows = values.value(listKey).toList();
        if (resultShape == QStringLiteral("wallpapers")) {
            QVariantList combined = WallpaperService::builtInCatalog();
            for (QVariant value : rows) {
                QVariantMap row = value.toMap();
                row.insert(QStringLiteral("builtIn"), false);
                row.insert(QStringLiteral("id"), QStringLiteral("custom:") + row.value(QStringLiteral("id")).toString());
                combined.push_back(row);
            }
            rows = combined;
        }
        if (resultShape == QStringLiteral("applications")) rows = sanitizeApplications(rows);
        QVariantMap paged = pageList(rows, false);
        data.insert(listKey, paged.value(QStringLiteral("items")));
        data.insert(QStringLiteral("page"), paged.value(QStringLiteral("page")));
        data.insert(QStringLiteral("pageSize"), paged.value(QStringLiteral("pageSize")));
        data.insert(QStringLiteral("total"), paged.value(QStringLiteral("total")));
        data.insert(QStringLiteral("truncated"), paged.value(QStringLiteral("truncated")));
        data.insert(QStringLiteral("hasMore"), paged.value(QStringLiteral("hasMore")));
        data.insert(QStringLiteral("source"), QStringLiteral("fresh-query"));
        if (resultShape == QStringLiteral("favorites")) {
            data.insert(QStringLiteral("sourceName"), values.value(QStringLiteral("source")));
        }
        if (resultShape == QStringLiteral("items")) {
            const bool available = values.value(QStringLiteral("available"), true).toBool();
            data.insert(QStringLiteral("available"), available);
            data.insert(QStringLiteral("source"), values.value(QStringLiteral("source"), QStringLiteral("fresh-query")));
            data.insert(QStringLiteral("sourceLimit"), 500);
            data.insert(QStringLiteral("totalKnown"), available && rows.size() < 500);
            if (rows.size() == 500) {
                data.insert(QStringLiteral("hasMore"), true);
                data.insert(QStringLiteral("truncated"), true);
            }
        }
    }
    finish(requestId, QStringLiteral("succeeded"), {}, std::move(data));
}

void ApplicationCommandService::onOperationFinished(
    quint64 operationId, application::OperationCoordinator::State state,
    domain::AppError error)
{
    Q_UNUSED(error);
    if (state != application::OperationCoordinator::State::Cancelled) return;
    const auto requestIt = m_requestByOperation.constFind(operationId);
    if (requestIt != m_requestByOperation.cend())
        finish(requestIt.value(), QStringLiteral("cancelled"), QStringLiteral("Request cancelled."),
               {{QStringLiteral("errorCode"), QStringLiteral("cancelled")}});
}

} // namespace something::services
