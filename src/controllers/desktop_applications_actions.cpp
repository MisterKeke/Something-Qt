#include "desktop_applications_controller.h"

#include "../services/desktop_applications_service.h"

#include <QImage>

#include <utility>

namespace something::controllers {

namespace {

QVariantMap stagedIconMap(const services::StagedDesktopAppIcon &icon)
{
    return {{QStringLiteral("filename"), icon.asset.filename},
            {QStringLiteral("mimeType"), icon.asset.mimeType},
            {QStringLiteral("byteSize"), icon.asset.byteSize},
            {QStringLiteral("stagingFilename"), icon.stagingFilename}};
}

} // namespace

void DesktopApplicationsController::launchApplication(qint64 id)
{
    if (m_busy || !m_ready) return;
    if (!supported()) {
        setError(QStringLiteral("Saved application launching is supported only on Windows."));
        return;
    }
    const auto operation = begin(Kind::LaunchGet, QStringLiteral("launch saved application"), id,
        true, QStringLiteral("This executable is unavailable. Locate its current .exe file."));
    if (operation.isValid()) submitStorage(operation.id.value, services::DesktopApplicationsService::get(id));
}

void DesktopApplicationsController::startLaunch(quint64 id, QVariantMap record)
{
    auto *native = m_platform;
    auto it = m_pending.find(id);
    if (it == m_pending.cend()) return;
    it->kind = Kind::LaunchRun;
    submitValue(id, [record = std::move(record), native](const application::CancellationToken &cancellation) {
        services::BoundedWorkerPool::ValueResult result;
        result.error = services::DesktopApplicationsService::launchSavedRecord(
            record, native, cancellation);
        return result;
    });
}

void DesktopApplicationsController::startIconImport(quint64 id, QVariantMap record)
{
    auto it = m_pending.find(id);
    if (it == m_pending.end()) return;
    it->kind = Kind::IconPrepare;
    it->oldIconFilename = record.value(QStringLiteral("iconFilename")).toString();
    const QString path = it->selectedPath;
    const QString profile = m_graph->profileDirectory();
    submitValue(id, [path, profile](const application::CancellationToken &cancellation) {
        services::BoundedWorkerPool::ValueResult result;
        services::StagedDesktopAppIcon icon;
        result.error = services::DesktopAppIconStore::stageImport(path, profile, cancellation, &icon);
        if (!result.error.isError()) result.values.insert(QStringLiteral("icon"), stagedIconMap(icon));
        return result;
    });
}

void DesktopApplicationsController::stageIconDeletion(quint64 id, QVariantMap record,
                                                       bool deleteApplication)
{
    auto it = m_pending.find(id);
    if (it == m_pending.end()) return;
    it->oldIconFilename = record.value(QStringLiteral("iconFilename")).toString();
    if (!it->oldIconFilename.isEmpty()
        && !services::DesktopAppIconStore::stageDeletion(
            m_graph->profileDirectory(), it->oldIconFilename, &it->stagedDeletion)) {
        fail(id, domain::AppError(domain::ErrorCategory::Storage));
        return;
    }
    it->kind = deleteApplication ? Kind::DeleteCommit : Kind::IconRemoveCommit;
    submitStorage(id, deleteApplication
        ? services::DesktopApplicationsService::remove(it->applicationId)
        : services::DesktopApplicationsService::removeIcon(it->applicationId));
}

} // namespace something::controllers
