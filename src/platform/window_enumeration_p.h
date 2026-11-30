#pragma once

#include "../application/cancellation_token.h"

#include <QString>
#include <QVector>

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#if defined(Q_OS_WIN)

namespace something::platform::windows {

struct WindowSnapshot final {
    HWND handle{nullptr};
    DWORD processId{0};
    QString title;
    QString processName;
    QString executablePath;
    QString processCreationIdentity;
    QString className;
    LONG_PTR extendedStyle{0};
    LONG_PTR style{0};
    bool visible{false};
    bool cloaked{false};
    bool minimized{false};
    bool active{false};
    bool taskbarRepresentative{false};
};

QVector<WindowSnapshot> enumerateSnapshots(const application::CancellationToken &cancellation,
                                           bool *cancelled, bool *failed,
                                           bool readTitles = true);

} // namespace something::platform::windows

#endif // Q_OS_WIN
