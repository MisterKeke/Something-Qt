#include "application_usage_platform.h"

#include "window_enumeration_p.h"

#include <QDir>
#include <QFileInfo>
#include <QHash>

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <type_traits>
#include <utility>

namespace something::platform {

#if defined(Q_OS_WIN)
namespace {

using windows::WindowSnapshot;
using windows::enumerateSnapshots;

bool isBorderlessFullscreen(HWND handle, LONG_PTR style)
{
    if (!handle || (style & WS_CAPTION) != 0) return false;
    RECT bounds{};
    if (!GetWindowRect(handle, &bounds)) return false;
    const HMONITOR monitor = MonitorFromWindow(handle, MONITOR_DEFAULTTONEAREST);
    if (!monitor) return false;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return false;
    constexpr LONG tolerance = 2;
    return std::abs(bounds.left - info.rcMonitor.left) <= tolerance
        && std::abs(bounds.top - info.rcMonitor.top) <= tolerance
        && std::abs(bounds.right - info.rcMonitor.right) <= tolerance
        && std::abs(bounds.bottom - info.rcMonitor.bottom) <= tolerance;
}

bool inputDesktopIsDefault(bool *available)
{
    if (available) *available = false;
    const std::unique_ptr<std::remove_pointer_t<HDESK>, decltype(&CloseDesktop)> desktop(
        OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS), &CloseDesktop);
    if (!desktop) return false;
    DWORD bytesNeeded = 0;
    GetUserObjectInformationW(desktop.get(), UOI_NAME, nullptr, 0, &bytesNeeded);
    if (bytesNeeded < sizeof(wchar_t)) return false;
    QVector<wchar_t> name(static_cast<qsizetype>(bytesNeeded / sizeof(wchar_t) + 1));
    const bool read = GetUserObjectInformationW(desktop.get(), UOI_NAME, name.data(),
                                                 static_cast<DWORD>(name.size() * sizeof(wchar_t)),
                                                 &bytesNeeded) != FALSE;
    if (!read) return false;
    if (available) *available = true;
    return QString::fromWCharArray(name.constData()).compare(QStringLiteral("Default"),
                                                              Qt::CaseInsensitive) == 0;
}

} // namespace
#endif

QVector<ApplicationUsageObservation> NativeApplicationUsagePlatform::snapshot(
    bool *succeeded, QString *diagnostic) const
{
    if (succeeded) *succeeded = false;
    if (diagnostic) diagnostic->clear();
#if defined(Q_OS_WIN)
    bool desktopAvailable = false;
    if (!inputDesktopIsDefault(&desktopAvailable)) {
        if (diagnostic) *diagnostic = desktopAvailable
            ? QStringLiteral("The Windows session is locked or on a secure desktop.")
            : QStringLiteral("The Windows input desktop is unavailable.");
        return {};
    }
    bool cancelled = false;
    bool failed = false;
    const QVector<WindowSnapshot> windows = enumerateSnapshots(
        application::CancellationToken{}, &cancelled, &failed, false);
    if (cancelled || failed) {
        if (diagnostic) *diagnostic = QStringLiteral("Windows window enumeration was interrupted.");
        return {};
    }

    struct ApplicationState final {
        ApplicationUsageObservation observation;
        bool foregroundFullscreen{false};
        bool foregroundWindowed{false};
        bool backgroundVisible{false};
        bool minimized{false};
    };
    QHash<QString, ApplicationState> grouped;
    for (const WindowSnapshot &window : windows) {
        if (!window.handle || !IsWindow(window.handle) || !window.visible || window.cloaked)
            continue;
        const bool appWindow = (window.extendedStyle & WS_EX_APPWINDOW) != 0;
        const bool toolWindow = (window.extendedStyle & WS_EX_TOOLWINDOW) != 0;
        if ((toolWindow && !appWindow) || (!appWindow && !window.taskbarRepresentative)) continue;

        const QFileInfo executable(window.executablePath);
        QString applicationId;
        if (!window.executablePath.isEmpty()) {
            const QString normalized = QDir::cleanPath(executable.absoluteFilePath()).toCaseFolded();
            applicationId = QStringLiteral("path:%1").arg(normalized);
        } else {
            applicationId = QStringLiteral("process:%1").arg(window.processCreationIdentity);
        }
        auto it = grouped.find(applicationId);
        if (it == grouped.end()) {
            ApplicationState app;
            app.observation.applicationId = applicationId;
            app.observation.executablePath = window.executablePath.isEmpty()
                ? QString() : executable.absoluteFilePath();
            app.observation.executableName = executable.fileName();
            app.observation.displayName = executable.completeBaseName();
            if (app.observation.executableName.isEmpty())
                app.observation.executableName = window.processName;
            if (app.observation.displayName.isEmpty())
                app.observation.displayName = QFileInfo(app.observation.executableName).completeBaseName();
            if (app.observation.displayName.isEmpty())
                app.observation.displayName = QStringLiteral("Application (process %1)")
                    .arg(window.processId);
            app.observation.processIdentity = window.processCreationIdentity;
            it = grouped.insert(applicationId, std::move(app));
        }
        if (window.active) {
            if (isBorderlessFullscreen(window.handle, window.style)) it->foregroundFullscreen = true;
            else it->foregroundWindowed = true;
        } else if (!window.minimized) {
            it->backgroundVisible = true;
        } else {
            it->minimized = true;
        }
    }

    QVector<ApplicationUsageObservation> result;
    result.reserve(grouped.size());
    for (auto it = grouped.begin(); it != grouped.end(); ++it) {
        if (it->foregroundFullscreen)
            it->observation.state = QStringLiteral("ForegroundFullscreen");
        else if (it->foregroundWindowed)
            it->observation.state = QStringLiteral("ForegroundWindowed");
        else if (it->backgroundVisible)
            it->observation.state = QStringLiteral("BackgroundVisible");
        else if (it->minimized)
            it->observation.state = QStringLiteral("Minimized");
        else
            it->observation.state = QStringLiteral("Unknown");
        result.push_back(it->observation);
    }
    std::sort(result.begin(), result.end(), [](const auto &left, const auto &right) {
        const int nameOrder = QString::compare(left.displayName, right.displayName,
                                               Qt::CaseInsensitive);
        return nameOrder == 0 ? left.applicationId < right.applicationId : nameOrder < 0;
    });
    if (succeeded) *succeeded = true;
    return result;
#else
    if (diagnostic) *diagnostic = QStringLiteral("Application usage tracking is available on Windows.");
    return {};
#endif
}

} // namespace something::platform
