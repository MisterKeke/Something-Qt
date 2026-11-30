#pragma once

#include "automation_execution_service.h"
#include "bounded_worker_pool.h"
#include "../platform/desktop_applications_platform.h"
#include "../storage/storage_worker.h"

#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QUrl>

#include <functional>

namespace something::services {

// Owns the external-effect and target-lookup path for admitted automation
// actions. Sequencing, cancellation state and durable action history remain in
// AutomationExecutionService and the controller's existing graph adapters.
class AutomationActionDispatcher final {
public:
    struct NotificationPresentation final {
        bool shown{false};
        bool queuedForInAppDelivery{false};
    };

    using ActionRequest = AutomationExecutionService::ActionRequest;
    using LookupCompletion = std::function<void(const QVariantMap &, domain::AppError)>;
    using ValueCompletion = std::function<void(const QVariantMap &, domain::AppError)>;

    struct Ports final {
        platform::DesktopApplicationsPlatform *desktopPlatform{nullptr};
        std::function<bool(const domain::AutomationRule &)> mayContinue;
        std::function<NotificationPresentation(const QString &, const QString &)> showNotification;
        std::function<bool(const QUrl &)> openUrl;
        std::function<void(storage::StorageCommand, QString, LookupCompletion)> lookupTarget;
        std::function<void(BoundedWorkerPool::ValueWork, QString, ValueCompletion)> submitLaunch;
        std::function<void(const ActionRequest &, const QVariantMap &, bool)> recordLaunchTargets;
    };

    explicit AutomationActionDispatcher(AutomationExecutionService *executionService = nullptr);

    void setPorts(Ports ports);
    void dispatch(const ActionRequest &request);

private:
    void complete(const ActionRequest &request, QString status, QString errorMessage,
                  bool persistIfRetired = false);

    AutomationExecutionService *m_executionService{nullptr};
    platform::DesktopApplicationsPlatform *m_desktopPlatform{nullptr};
    Ports m_ports;
};

} // namespace something::services
