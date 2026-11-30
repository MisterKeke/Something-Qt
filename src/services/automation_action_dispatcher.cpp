#include "automation_action_dispatcher.h"

#include "desktop_applications_service.h"
#include "setups_service.h"

#include <utility>

namespace something::services {
namespace {

QVariantMap appErrorValues(domain::AppError error, const QString &fallback)
{
    const QString message = error.isCancelled() ? QStringLiteral("Action canceled.")
        : error.isError() ? (error.userMessage().isEmpty() ? fallback : error.userMessage())
                          : QString();
    return {{QStringLiteral("errorMessage"), message},
            {QStringLiteral("status"), error.isCancelled() ? QStringLiteral("canceled")
                : error.isError() ? QStringLiteral("failed") : QStringLiteral("succeeded")}};
}

QString safeTriggerTitle(const QString &trigger)
{
    if (trigger.startsWith(QStringLiteral("task."))) return QStringLiteral("Task");
    if (trigger.startsWith(QStringLiteral("application."))) return QStringLiteral("Application");
    if (trigger.startsWith(QStringLiteral("steam."))) return QStringLiteral("Steam");
    return QStringLiteral("Schedule");
}

} // namespace

AutomationActionDispatcher::AutomationActionDispatcher(
    AutomationExecutionService *executionService)
    : m_executionService(executionService)
{
}

void AutomationActionDispatcher::setPorts(Ports ports)
{
    m_desktopPlatform = ports.desktopPlatform;
    m_ports = std::move(ports);
}

void AutomationActionDispatcher::dispatch(const ActionRequest &request)
{
    if (!m_executionService) return;
    const domain::AutomationAction &action = request.action;

    if (action.type == QStringLiteral("show_notification")) {
        bool valid = false;
        const QString message = domain::AutomationRules::expandNotification(
            action.message, request.event, &valid);
        if (!valid) {
            complete(request, QStringLiteral("failed"),
                QStringLiteral("Notification contains a placeholder unavailable for this event."));
            return;
        }
        const NotificationPresentation presentation = m_ports.showNotification
            ? m_ports.showNotification(safeTriggerTitle(request.event.type), message)
            : NotificationPresentation{};
        complete(request, presentation.shown ? QStringLiteral("succeeded")
                                             : QStringLiteral("failed"),
            !presentation.shown ? QStringLiteral("Notification could not be displayed.")
                : presentation.queuedForInAppDelivery
                    ? QStringLiteral("Queued for in-app delivery. Message: ") + message.left(900)
                    : QString());
        return;
    }

    if (action.type == QStringLiteral("open_url")) {
        const QUrl url(action.url, QUrl::StrictMode);
        const bool opened = (url.scheme() == QStringLiteral("https")
                || url.scheme() == QStringLiteral("http"))
            && !url.host().isEmpty() && url.userName().isEmpty() && url.password().isEmpty()
            && m_ports.openUrl && m_ports.openUrl(url);
        complete(request, opened ? QStringLiteral("succeeded") : QStringLiteral("failed"),
            opened ? QString() : QStringLiteral("URL is invalid or could not be opened."));
        return;
    }

    const bool setup = action.type == QStringLiteral("launch_setup");
    if (action.type != QStringLiteral("launch_application") && !setup) {
        complete(request, QStringLiteral("failed"), QStringLiteral("Unsupported action type."));
        return;
    }

    const QString purpose = setup ? QStringLiteral("load automation setup target")
                                  : QStringLiteral("load automation application target");
    const storage::StorageCommand lookup = setup
        ? SetupsService::launchData(action.targetId)
        : DesktopApplicationsService::get(action.targetId);
    if (!m_ports.lookupTarget) {
        complete(request, QStringLiteral("failed"),
                 QStringLiteral("Action target could not be loaded."), true);
        return;
    }

    m_ports.lookupTarget(lookup, purpose,
        [this, request, setup](const QVariantMap &values, domain::AppError error) {
        if (error.isError() || error.isCancelled()) {
            const QString message = error.category() == domain::ErrorCategory::NotFound
                ? (setup ? QStringLiteral("Selected Setup no longer exists.")
                         : QStringLiteral("Target application not found."))
                : (error.isCancelled() ? QStringLiteral("Action canceled.")
                                       : QStringLiteral("Action target could not be loaded."));
            // Preserve the lookup result if shutdown retired the execution while
            // this already-submitted target lookup was pending.
            complete(request, error.isCancelled() ? QStringLiteral("canceled")
                                                   : QStringLiteral("failed"),
                     message, true);
            return;
        }

        const auto execution = m_executionService->execution(request.executionId);
        if (!execution) return;
        if (execution->stopping || (m_ports.mayContinue
            && !m_ports.mayContinue(execution->rule))) {
            m_executionService->requestFinish(request.executionId, QStringLiteral("canceled"),
                QStringLiteral("Rule was disabled, changed, or paused before the launch began."));
            return;
        }

        const QVariantMap applicationRecord = values.value(QStringLiteral("application")).toMap();
        const QVariantList setupApplications = values.value(QStringLiteral("applications")).toList();
        if (m_ports.recordLaunchTargets)
            m_ports.recordLaunchTargets(request, values, setup);

        const auto cancellation = m_executionService->beginCancellableLaunch(request.executionId);
        if (!cancellation) return;
        const application::CancellationSource executionCancellation = *cancellation;
        const auto native = m_desktopPlatform;
        const auto work = [setup, native, applicationRecord, setupApplications,
                           executionCancellation](const application::CancellationToken &token) {
            BoundedWorkerPool::ValueResult result;
            const application::CancellationToken executionToken = executionCancellation.token();
            if (!setup) {
                result.error = DesktopApplicationsService::launchSavedRecord(
                    applicationRecord, native, token, &executionToken);
                result.values = appErrorValues(result.error,
                    QStringLiteral("Target application could not be launched."));
                return result;
            }
            const SetupLaunchSummary summary = SetupsService::launchMembers(setupApplications,
                token, executionCancellation, [native](const QVariantMap &record,
                    const application::CancellationToken &appToken,
                    const application::CancellationToken &userToken) {
                    return DesktopApplicationsService::launchSavedRecord(
                        record, native, appToken, &userToken);
                });
            const bool succeeded = !summary.cancelled && summary.attempted > 0
                && summary.launched == summary.attempted;
            result.values.insert(QStringLiteral("status"), summary.cancelled
                ? QStringLiteral("canceled") : succeeded ? QStringLiteral("succeeded")
                    : QStringLiteral("failed"));
            if (summary.cancelled) result.error = domain::AppError::cancelled();
            else if (!succeeded) result.error = domain::AppError(domain::ErrorCategory::Provider);
            result.values.insert(QStringLiteral("attemptedApplications"), summary.attempted);
            result.values.insert(QStringLiteral("launchedApplications"), summary.launched);
            result.values.insert(QStringLiteral("errorMessage"), summary.cancelled
                ? QStringLiteral("Setup launch canceled after starting %1 of %2 applications.")
                      .arg(summary.launched).arg(setupApplications.size()) : succeeded ? QString()
                    : QStringLiteral("Setup could not launch all saved applications."));
            return result;
        };
        const auto completed = [this, request](const QVariantMap &result,
                                                domain::AppError launchError) {
            if (!m_executionService->execution(request.executionId)) return;
            QString status = result.value(QStringLiteral("status")).toString();
            if (status.isEmpty()) status = launchError.isCancelled()
                ? QStringLiteral("canceled") : QStringLiteral("failed");
            complete(request, std::move(status),
                     result.value(QStringLiteral("errorMessage")).toString());
        };
        if (m_ports.submitLaunch)
            m_ports.submitLaunch(work, QStringLiteral("execute automation launch"), completed);
        else
            completed({}, domain::AppError(domain::ErrorCategory::CapabilityUnavailable));
    });
}

void AutomationActionDispatcher::complete(const ActionRequest &request, QString status,
    QString errorMessage, bool persistIfRetired)
{
    if (m_executionService)
        m_executionService->completeAction(request, std::move(status),
                                           std::move(errorMessage), persistIfRetired);
}

} // namespace something::services
