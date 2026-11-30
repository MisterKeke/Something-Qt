#pragma once

#include "application_service_graph.h"

#include <QHash>

#include <optional>
#include <utility>

namespace something::application {

// Shared bookkeeping for GUI-thread controllers that route storage replies by
// operation ID. Feature state and result interpretation remain with each caller.
template<typename Route>
class StorageOperationRouter final {
public:
    struct Pending final {
        OperationContext operation;
        Route route;
        bool submissionStarted{false};
    };

    enum class Submission { Accepted, Rejected, RepliedBeforeReturn, Superseded };

    bool track(const OperationContext &operation, Route route)
    {
        if (!operation.isValid() || m_pending.contains(operation.id.value)) return false;
        m_pending.insert(operation.id.value, Pending{operation, std::move(route)});
        return true;
    }

    Submission submit(ApplicationServiceGraph &graph, const OperationContext &operation,
                      storage::StorageCommand command)
    {
        Q_ASSERT(operation.isValid());
        auto pending = m_pending.find(operation.id.value);
        if (pending == m_pending.end()) return Submission::Superseded;
        pending->submissionStarted = true;
        if (graph.submitStorage(operation, std::move(command))) return Submission::Accepted;

        // Some graph rejections publish storageOperationFinished synchronously.
        // If the feature callback already retired the route, do not report a
        // second rejection to the caller.
        return retire(operation.id.value)
            ? Submission::Rejected : Submission::RepliedBeforeReturn;
    }

    std::optional<Pending> retire(quint64 operationId)
    {
        auto it = m_pending.find(operationId);
        if (it == m_pending.end()) return std::nullopt;
        Pending pending = std::move(it.value());
        m_pending.erase(it);
        return pending;
    }

    void cancel(ApplicationServiceGraph &graph, quint64 &operationId)
    {
        if (operationId == 0) return;
        const OperationId id{std::exchange(operationId, quint64{0})};
        const auto pending = retire(id.value);
        graph.cancelOperation(id);
        // An operation retired during the starting notification has no worker
        // reply to finish it. Once submission starts, the graph owns completion.
        if (pending && !pending->submissionStarted)
            graph.completeOperation(id, domain::AppError::cancelled());
    }

private:
    QHash<quint64, Pending> m_pending;
};

} // namespace something::application
