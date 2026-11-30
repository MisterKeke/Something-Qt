#include "window_enumeration_p.h"

#if defined(Q_OS_WIN)
#include <dwmapi.h>
#endif

#include <QFileInfo>
#include <QHash>
#include <QSet>

#include <algorithm>
#include <memory>
#include <utility>

#if defined(Q_OS_WIN)

namespace something::platform::windows {
namespace {

using ProcessHandle = std::unique_ptr<void, decltype(&CloseHandle)>;

struct EnumerationContext final {
    struct ProcessMetadata final { QString imagePath; QString creationIdentity; };
    QVector<WindowSnapshot> snapshots;
    QHash<DWORD, ProcessMetadata> processMetadata;
    application::CancellationToken cancellation;
    DWORD currentProcessId{0};
    HWND foreground{nullptr};
    bool readTitles{true};
    bool cancelled{false};
    bool failed{false};
};

bool isShellClass(QString className)
{
    className = className.trimmed().toLower();
    return className == QStringLiteral("shell_traywnd")
        || className == QStringLiteral("shell_secondarytraywnd")
        || className == QStringLiteral("progman")
        || className == QStringLiteral("workerw");
}

bool isTaskbarRepresentative(HWND handle)
{
    HWND root = GetAncestor(handle, GA_ROOTOWNER);
    if (!root) root = handle;
    HWND current = root;
    QSet<quintptr> visited;
    while (current) {
        const quintptr identity = reinterpret_cast<quintptr>(current);
        if (visited.contains(identity)) return true;
        visited.insert(identity);
        const HWND popup = GetLastActivePopup(current);
        if (!popup || popup == current) return current == handle;
        if (IsWindowVisible(popup)) return popup == handle;
        current = popup;
    }
    return root == handle;
}

QString processImagePath(DWORD processId)
{
    const ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId),
                                &CloseHandle);
    if (!process) return {};
    QString result;
    for (DWORD capacity : {DWORD(260), DWORD(32768)}) {
        QVector<wchar_t> buffer(static_cast<qsizetype>(capacity));
        DWORD length = capacity;
        if (QueryFullProcessImageNameW(process.get(), 0, buffer.data(), &length) && length > 0
            && length <= capacity) {
            result = QString::fromWCharArray(buffer.constData(), static_cast<qsizetype>(length));
            break;
        }
    }
    return result;
}

QString processCreationIdentity(DWORD processId)
{
    const ProcessHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId),
                                &CloseHandle);
    if (!process) return QStringLiteral("pid:%1:unavailable").arg(processId);
    FILETIME created{}, exited{}, kernel{}, user{};
    const bool succeeded = GetProcessTimes(process.get(), &created, &exited, &kernel, &user) != FALSE;
    if (!succeeded) return QStringLiteral("pid:%1:unavailable").arg(processId);
    ULARGE_INTEGER value{};
    value.LowPart = created.dwLowDateTime;
    value.HighPart = created.dwHighDateTime;
    return QStringLiteral("pid:%1:%2").arg(processId).arg(value.QuadPart);
}

WindowSnapshot readWindow(HWND handle, HWND foreground, bool readTitle)
{
    WindowSnapshot item;
    item.handle = handle;
    if (!IsWindow(handle)) return item;
    item.visible = IsWindowVisible(handle) != FALSE;
    item.extendedStyle = GetWindowLongPtrW(handle, GWL_EXSTYLE);
    item.style = GetWindowLongPtrW(handle, GWL_STYLE);
    item.processId = 0;
    GetWindowThreadProcessId(handle, &item.processId);
    item.active = handle == foreground;
    item.minimized = IsIconic(handle) != FALSE;
    item.taskbarRepresentative = isTaskbarRepresentative(handle);

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(handle, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))))
        item.cloaked = cloaked != 0;

    wchar_t classBuffer[256]{};
    const int classLength = GetClassNameW(handle, classBuffer, 256);
    if (classLength > 0) item.className = QString::fromWCharArray(classBuffer, classLength);

    if (readTitle) {
        const int titleLength = std::clamp(GetWindowTextLengthW(handle), 0, 4096);
        if (titleLength > 0) {
            QVector<wchar_t> title(static_cast<qsizetype>(titleLength + 1));
            const int copied = GetWindowTextW(handle, title.data(), titleLength + 1);
            if (copied > 0) item.title = QString::fromWCharArray(title.constData(), copied).trimmed();
        }
    }
    return item;
}

bool shouldReadProcess(const WindowSnapshot &item, DWORD currentProcessId)
{
    if (!item.handle || !item.visible || item.cloaked || item.processId == 0
        || item.processId == currentProcessId || isShellClass(item.className)) return false;
    const bool appWindow = (item.extendedStyle & WS_EX_APPWINDOW) != 0;
    const bool toolWindow = (item.extendedStyle & WS_EX_TOOLWINDOW) != 0;
    if (toolWindow && !appWindow) return false;
    return appWindow || item.taskbarRepresentative;
}

BOOL CALLBACK enumerateWindow(HWND handle, LPARAM parameter)
{
    auto *context = reinterpret_cast<EnumerationContext *>(parameter);
    if (!context) return FALSE;
    if (context->cancellation.isCancellationRequested()) {
        context->cancelled = true;
        return FALSE;
    }
    WindowSnapshot item = readWindow(handle, context->foreground, context->readTitles);
    if (shouldReadProcess(item, context->currentProcessId)) {
        auto metadata = context->processMetadata.find(item.processId);
        if (metadata == context->processMetadata.cend()) {
            EnumerationContext::ProcessMetadata entry;
            entry.imagePath = processImagePath(item.processId);
            entry.creationIdentity = processCreationIdentity(item.processId);
            metadata = context->processMetadata.insert(item.processId, std::move(entry));
        }
        item.executablePath = metadata->imagePath;
        item.processName = QFileInfo(item.executablePath).fileName();
        item.processCreationIdentity = metadata->creationIdentity;
        if (context->readTitles && item.title.isEmpty() && item.processName.isEmpty()) return TRUE;
        context->snapshots.push_back(std::move(item));
    }
    return TRUE;
}

} // namespace

QVector<WindowSnapshot> enumerateSnapshots(const application::CancellationToken &cancellation,
                                           bool *cancelled, bool *failed,
                                           bool readTitles)
{
    EnumerationContext context;
    context.cancellation = cancellation;
    context.currentProcessId = GetCurrentProcessId();
    context.foreground = GetForegroundWindow();
    context.readTitles = readTitles;
    SetLastError(ERROR_SUCCESS);
    const BOOL result = EnumWindows(enumerateWindow, reinterpret_cast<LPARAM>(&context));
    if (cancelled) *cancelled = context.cancelled || cancellation.isCancellationRequested();
    if (!result && !context.cancelled && !cancellation.isCancellationRequested()
        && GetLastError() != ERROR_SUCCESS) context.failed = true;
    if (failed) *failed = context.failed;
    return context.snapshots;
}

} // namespace something::platform::windows

#endif // Q_OS_WIN
