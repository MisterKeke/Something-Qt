#include "desktop_applications_platform.h"
#include "window_enumeration_p.h"

#include <QFileInfo>
#include <QBuffer>
#include <QDir>
#include <QMutexLocker>
#include <QProcess>
#include <QSet>
#include <QDateTime>

#if defined(Q_OS_WIN)
#include <shellapi.h>
#endif

#include <algorithm>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>

namespace something::platform {
namespace {

#if defined(Q_OS_WIN)

using windows::WindowSnapshot;
using windows::enumerateSnapshots;

QString windowIdentity(DWORD processId, HWND handle)
{
    return QStringLiteral("%1:%2")
        .arg(processId)
        .arg(static_cast<qulonglong>(reinterpret_cast<quintptr>(handle)));
}

bool parseWindowIdentity(const QString &id, DWORD *processId, HWND *handle)
{
    if (!processId || !handle || id.isEmpty() || id.trimmed() != id) return false;
    const QStringList parts = id.split(QLatin1Char(':'));
    if (parts.size() != 2 || parts[0].isEmpty() || parts[1].isEmpty()) return false;
    for (const QString &part : parts) {
        for (const QChar ch : part) if (ch < QLatin1Char('0') || ch > QLatin1Char('9')) return false;
    }
    bool processOk = false;
    bool handleOk = false;
    const qulonglong processValue = parts[0].toULongLong(&processOk, 10);
    const qulonglong handleValue = parts[1].toULongLong(&handleOk, 10);
    if (!processOk || !handleOk || processValue == 0 || handleValue == 0
        || processValue > MAXDWORD || handleValue > std::numeric_limits<quintptr>::max()) return false;
    *processId = static_cast<DWORD>(processValue);
    *handle = reinterpret_cast<HWND>(static_cast<quintptr>(handleValue));
    return true;
}

QImage imageFromIcon(HICON icon)
{
    if (!icon) return {};
    constexpr int iconSize = 32;
    HDC screen = GetDC(nullptr);
    if (!screen) return {};
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = iconSize;
    info.bmiHeader.biHeight = -iconSize;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    HDC memory = CreateCompatibleDC(screen);
    if (!bitmap || !memory || !pixels) {
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        ReleaseDC(nullptr, screen);
        return {};
    }
    HGDIOBJ previous = SelectObject(memory, bitmap);
    std::memset(pixels, 0, iconSize * iconSize * 4);
    const BOOL drawn = DrawIconEx(memory, 0, 0, icon, iconSize, iconSize, 0, nullptr, DI_NORMAL);
    QImage image;
    if (drawn) {
        const QImage view(static_cast<const uchar *>(pixels), iconSize, iconSize,
                          iconSize * 4, QImage::Format_ARGB32);
        image = view.copy();
    }
    if (previous) SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return image;
}

QImage executableIcon(const QString &path)
{
    if (path.isEmpty()) return {};
    SHFILEINFOW info{};
    const auto *nativePath = reinterpret_cast<const wchar_t *>(path.utf16());
    if (!SHGetFileInfoW(nativePath, 0, &info, sizeof(info), SHGFI_ICON | SHGFI_LARGEICON)
        || !info.hIcon) return {};
    const std::unique_ptr<std::remove_pointer_t<HICON>, decltype(&DestroyIcon)> icon(
        info.hIcon, &DestroyIcon);
    return imageFromIcon(icon.get());
}

QImage windowIcon(const WindowSnapshot &snapshot)
{
    if (!snapshot.handle || !IsWindow(snapshot.handle)) return {};
    HICON icon = nullptr;
    DWORD_PTR result = 0;
    for (WPARAM kind : {WPARAM(ICON_BIG), WPARAM(ICON_SMALL2), WPARAM(ICON_SMALL)}) {
        if (SendMessageTimeoutW(snapshot.handle, WM_GETICON, kind, 0,
                                SMTO_ABORTIFHUNG | SMTO_BLOCK, 80, &result) && result) {
            icon = reinterpret_cast<HICON>(result);
            break;
        }
    }
    if (!icon) {
        const ULONG_PTR classIcon = GetClassLongPtrW(snapshot.handle, GCLP_HICON);
        if (classIcon) icon = reinterpret_cast<HICON>(classIcon);
    }
    if (!icon) {
        const ULONG_PTR smallIcon = GetClassLongPtrW(snapshot.handle, GCLP_HICONSM);
        if (smallIcon) icon = reinterpret_cast<HICON>(smallIcon);
    }
    if (icon) {
        const QImage image = imageFromIcon(icon);
        if (!image.isNull()) return image;
    }
    return executableIcon(snapshot.executablePath);
}

QString iconDataUrl(const WindowSnapshot &snapshot)
{
    const QImage image = windowIcon(snapshot);
    if (image.isNull()) return {};
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG")) return {};
    return QStringLiteral("data:image/png;base64,%1")
        .arg(QString::fromLatin1(bytes.toBase64()));
}

#endif // Q_OS_WIN

} // namespace

bool NativeDesktopApplicationsPlatform::supported() const noexcept
{
#if defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}

domain::AppError NativeDesktopApplicationsPlatform::resolveExecutable(
    const QString &selectedPath, QString *canonicalPath) const
{
    if (!supported()) return domain::AppError(domain::ErrorCategory::CapabilityUnavailable);
    if (!canonicalPath || selectedPath.trimmed().isEmpty())
        return domain::AppError(domain::ErrorCategory::Validation);
    const QFileInfo info(selectedPath.trimmed());
    if (!info.isAbsolute() || info.suffix().compare(QStringLiteral("exe"), Qt::CaseInsensitive) != 0
        || !info.exists() || !info.isFile() || !info.isReadable())
        return domain::AppError(domain::ErrorCategory::Validation);
    const QString resolved = info.canonicalFilePath();
    if (resolved.isEmpty()) return domain::AppError(domain::ErrorCategory::Validation);
    *canonicalPath = QDir::cleanPath(resolved);
    return domain::AppError::none();
}

QImage NativeDesktopApplicationsPlatform::extractExecutableIcon(
    const QString &canonicalPath, const application::CancellationToken &cancellation) const
{
    if (cancellation.isCancellationRequested()) return {};
#if defined(Q_OS_WIN)
    const QFileInfo file(canonicalPath);
    if (!file.exists() || !file.isFile()) return {};
    const QString pathKey = file.canonicalFilePath().toCaseFolded();
    const QString sourceKey = QStringLiteral("%1:%2:%3")
        .arg(pathKey).arg(file.size()).arg(file.lastModified().toMSecsSinceEpoch());
    {
        QMutexLocker lock(&m_iconMutex);
        const auto previous = m_iconSourceKeys.constFind(pathKey);
        if (previous != m_iconSourceKeys.cend() && *previous == sourceKey) {
            const auto cached = m_iconCache.constFind(pathKey);
            if (cached != m_iconCache.cend()) return *cached; // Null is a cached extraction failure too.
        }
    }
    const QImage extracted = executableIcon(canonicalPath);
    if (!cancellation.isCancellationRequested()) {
        QMutexLocker lock(&m_iconMutex);
        m_iconCache.insert(pathKey, extracted);
        m_iconSourceKeys.insert(pathKey, sourceKey);
        while (m_iconCache.size() > 128) {
            const QString key = m_iconCache.constBegin().key();
            m_iconCache.remove(key);
            m_iconSourceKeys.remove(key);
        }
    }
    return extracted;
#else
    Q_UNUSED(canonicalPath)
    return {};
#endif
}

domain::AppError NativeDesktopApplicationsPlatform::launchExecutable(
    const QString &canonicalPath, const application::CancellationToken &cancellation) const
{
    if (!supported()) return domain::AppError(domain::ErrorCategory::CapabilityUnavailable);
    if (cancellation.isCancellationRequested()) return domain::AppError::cancelled();
    QString resolved;
    const domain::AppError validation = resolveExecutable(canonicalPath, &resolved);
    if (validation.isError()) return validation;
    if (cancellation.isCancellationRequested()) return domain::AppError::cancelled();
    // QProcess starts the validated executable directly with an empty argument
    // vector. The child process is detached and remains independent at shutdown.
    return QProcess::startDetached(resolved, {}, QFileInfo(resolved).absolutePath())
        ? domain::AppError::none()
        : domain::AppError(domain::ErrorCategory::Platform);
}

bool NativeRunningWindowsPlatform::supported() const noexcept
{
#if defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}

QVector<RunningWindow> NativeRunningWindowsPlatform::list(
    const application::CancellationToken &cancellation, domain::AppError *error)
{
    if (error) *error = domain::AppError::none();
    if (!supported()) {
        if (error) *error = domain::AppError(domain::ErrorCategory::CapabilityUnavailable);
        return {};
    }
#if defined(Q_OS_WIN)
    bool cancelled = false;
    bool failed = false;
    const QVector<WindowSnapshot> snapshots = enumerateSnapshots(cancellation, &cancelled, &failed);
    if (cancelled) {
        if (error) *error = domain::AppError::cancelled();
        return {};
    }
    if (failed) {
        if (error) *error = domain::AppError(domain::ErrorCategory::Platform);
        return {};
    }
    QVector<RunningWindow> windows;
    QSet<QString> seen;
    QSet<QString> presentIcons;
    for (qsizetype index = 0; index < snapshots.size(); ++index) {
        if (index % 16 == 0 && cancellation.isCancellationRequested()) {
            if (error) *error = domain::AppError::cancelled();
            return {};
        }
        const WindowSnapshot &snapshot = snapshots.at(index);
        if (!IsWindow(snapshot.handle) || !snapshot.visible || snapshot.cloaked) continue;
        const bool appWindow = (snapshot.extendedStyle & WS_EX_APPWINDOW) != 0;
        const bool toolWindow = (snapshot.extendedStyle & WS_EX_TOOLWINDOW) != 0;
        if ((toolWindow && !appWindow) || (!appWindow && !snapshot.taskbarRepresentative)) continue;
        const QString id = windowIdentity(snapshot.processId, snapshot.handle);
        if (seen.contains(id)) continue;
        seen.insert(id);
        presentIcons.insert(id);
        QString icon;
        bool iconCached = false;
        {
            QMutexLocker lock(&m_iconMutex);
            iconCached = m_iconCache.contains(id);
            if (iconCached) icon = m_iconCache.value(id);
        }
        if (!iconCached) {
            icon = iconDataUrl(snapshot);
            QMutexLocker lock(&m_iconMutex);
            m_iconCache.insert(id, icon);
        }
        windows.push_back({id, snapshot.title, snapshot.processName, icon,
                           snapshot.minimized, snapshot.active});
    }
    {
        QMutexLocker lock(&m_iconMutex);
        for (auto it = m_iconCache.begin(); it != m_iconCache.end();) {
            if (!presentIcons.contains(it.key())) it = m_iconCache.erase(it);
            else ++it;
        }
        while (m_iconCache.size() > 256) m_iconCache.erase(m_iconCache.begin());
    }
    std::sort(windows.begin(), windows.end(), [](const RunningWindow &left,
                                                  const RunningWindow &right) {
        const int title = QString::compare(left.title, right.title, Qt::CaseInsensitive);
        if (title != 0) return title < 0;
        const int process = QString::compare(left.processName, right.processName, Qt::CaseInsensitive);
        if (process != 0) return process < 0;
        return left.id < right.id;
    });
    return windows;
#else
    Q_UNUSED(cancellation)
    return {};
#endif
}

WindowActionResult NativeRunningWindowsPlatform::activate(
    const QString &windowId, const application::CancellationToken &cancellation)
{
    if (!supported()) return WindowActionResult::Unsupported;
    if (cancellation.isCancellationRequested()) return WindowActionResult::Cancelled;
#if defined(Q_OS_WIN)
    DWORD expectedProcessId = 0;
    HWND handle = nullptr;
    if (!parseWindowIdentity(windowId, &expectedProcessId, &handle))
        return WindowActionResult::InvalidId;
    if (!IsWindow(handle)) return WindowActionResult::Unavailable;
    bool cancelled = false;
    bool failed = false;
    const QVector<WindowSnapshot> snapshots = enumerateSnapshots(cancellation, &cancelled, &failed);
    if (cancelled) return WindowActionResult::Cancelled;
    if (failed) return WindowActionResult::Failed;
    const auto it = std::find_if(snapshots.cbegin(), snapshots.cend(),
        [handle, expectedProcessId](const WindowSnapshot &item) {
            return item.handle == handle && item.processId == expectedProcessId;
        });
    if (it == snapshots.cend() || !IsWindow(handle)) return WindowActionResult::Unavailable;
    const bool appWindow = (it->extendedStyle & WS_EX_APPWINDOW) != 0;
    const bool toolWindow = (it->extendedStyle & WS_EX_TOOLWINDOW) != 0;
    if (!it->visible || it->cloaked || (toolWindow && !appWindow)
        || (!appWindow && !it->taskbarRepresentative)) return WindowActionResult::Unavailable;
    if (cancellation.isCancellationRequested()) return WindowActionResult::Cancelled;
    if (it->minimized) ShowWindowAsync(handle, SW_RESTORE);
    BringWindowToTop(handle);
    return SetForegroundWindow(handle) ? WindowActionResult::Activated
                                       : WindowActionResult::ActivationRefused;
#else
    Q_UNUSED(windowId)
    return WindowActionResult::Unsupported;
#endif
}

} // namespace something::platform
