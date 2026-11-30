#include "desktop_applications_controller.h"

#include "../services/desktop_applications_service.h"

#include <QBuffer>
#include <QImage>
#include <QIODevice>

#include <utility>

namespace something::controllers {

namespace {

QString iconDataUrl(const QImage &image)
{
    if (image.isNull()) return {};
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) return {};
    return QStringLiteral("data:image/png;base64,%1").arg(QString::fromLatin1(bytes.toBase64()));
}

} // namespace

void DesktopApplicationsController::reload()
{
    if (!m_ready || !m_pageVisible) return;
    if (m_listOperation) {
        const quint64 old = m_listOperation;
        m_listOperation = 0;
        m_pending.remove(old);
        m_graph->cancelOperation({old});
    }
    const QString listFallback = m_applicationFilter == ApplicationFilter::Category
        ? QStringLiteral("That category no longer exists.") : QString();
    const auto operation = begin(Kind::List, QStringLiteral("list saved applications"),
                                 0, false, listFallback);
    if (!operation.isValid()) return;
    m_listOperation = operation.id.value;
    m_loading = true;
    m_errorMessage.clear();
    emit stateChanged();
    storage::StorageCommand command;
    if (m_applicationFilter == ApplicationFilter::Category)
        command = services::DesktopApplicationsService::listByCategory(m_filterCategoryId);
    else if (m_applicationFilter == ApplicationFilter::Uncategorized)
        command = services::DesktopApplicationsService::listUncategorized();
    else
        command = services::DesktopApplicationsService::list();
    submitStorage(operation.id.value, std::move(command));
}

void DesktopApplicationsController::loadAllApplications()
{
    m_applicationFilter = ApplicationFilter::All;
    m_filterCategoryId = 0;
    reload();
}

void DesktopApplicationsController::loadApplicationTargets()
{
    m_applicationTargetsRequested = true;
    if (!m_ready) return;
    m_applicationTargetsRequested = false;
    m_applicationFilter = ApplicationFilter::All;
    m_filterCategoryId = 0;
    if (m_listOperation) {
        const quint64 previous = m_listOperation;
        m_listOperation = 0;
        m_pending.remove(previous);
        m_graph->cancelOperation({previous});
    }
    const auto operation = begin(Kind::List, QStringLiteral("load saved application targets"));
    if (!operation.isValid()) return;
    m_listOperation = operation.id.value;
    m_loading = true;
    m_errorMessage.clear();
    emit stateChanged();
    submitStorage(operation.id.value, services::DesktopApplicationsService::list());
}

void DesktopApplicationsController::loadCategories()
{
    if (!m_ready || !m_pageVisible) return;
    if (m_categoriesOperation) {
        const quint64 old = m_categoriesOperation;
        m_categoriesOperation = 0;
        m_pending.remove(old);
        m_graph->cancelOperation({old});
    }
    const auto operation = begin(Kind::CategoriesList, QStringLiteral("list application categories"));
    if (!operation.isValid()) return;
    m_categoriesOperation = operation.id.value;
    m_categoriesLoading = true;
    emit stateChanged();
    submitStorage(operation.id.value, services::DesktopApplicationsService::listCategories());
}

void DesktopApplicationsController::loadApplicationsByCategory(qint64 categoryId)
{
    if (categoryId <= 0) {
        setError(QStringLiteral("Choose a valid application category."));
        return;
    }
    m_applicationFilter = ApplicationFilter::Category;
    m_filterCategoryId = categoryId;
    reload();
}

int DesktopApplicationsController::totalApplicationsCount() const
{
    int count = m_uncategorizedCount;
    for (int row = 0; row < m_categories.count(); ++row)
        count += m_categories.rowAt(row).value(QStringLiteral("applicationCount")).toInt();
    return count;
}

void DesktopApplicationsController::loadUncategorizedApplications()
{
    m_applicationFilter = ApplicationFilter::Uncategorized;
    m_filterCategoryId = 0;
    reload();
}

void DesktopApplicationsController::handleCategoriesResult(quint64 id, const QVariantMap &values)
{
    m_categories.replace(values.value(QStringLiteral("categories")).toList());
    m_uncategorizedCount = values.value(QStringLiteral("uncategorizedCount")).toInt();
    m_categoriesLoading = false;
    m_categoriesOperation = 0;
    succeed(id);
}

void DesktopApplicationsController::prepareListAvailability(quint64 id, const QVariantMap &values)
{
    m_pending[id].kind = Kind::ListAvailability;
    const QVariantList rows = values.value(QStringLiteral("applications")).toList();
    auto *native = m_platform;
    submitValue(id, [rows, native](const application::CancellationToken &cancellation) {
        services::BoundedWorkerPool::ValueResult result;
        QVariantList updated;
        updated.reserve(rows.size());
        for (const QVariant &item : rows) {
            if (cancellation.isCancellationRequested()) {
                result.error = domain::AppError::cancelled();
                return result;
            }
            QVariantMap row = item.toMap();
            QString resolved;
            const bool available = native->resolveExecutable(
                row.value(QStringLiteral("executablePath")).toString(), &resolved).category()
                    == domain::ErrorCategory::None;
            row.insert(QStringLiteral("available"), available);
            row.insert(QStringLiteral("nativeIconDataUrl"), available
                ? iconDataUrl(native->extractExecutableIcon(resolved, cancellation)) : QString());
            updated.push_back(row);
        }
        result.values.insert(QStringLiteral("applications"), updated);
        return result;
    });
}

void DesktopApplicationsController::publishApplicationList(quint64 id, const QVariantMap &values)
{
    m_applications.replace(values.value(QStringLiteral("applications")).toList());
    m_errorMessage.clear();
    m_loading = false;
    m_listOperation = 0;
    succeed(id);
}

} // namespace something::controllers
