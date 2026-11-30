#include "file_explorer_platform.h"

#if defined(Q_OS_WIN)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#endif

#include <memory>

namespace something::platform {
namespace {

#if defined(Q_OS_WIN)
class ComApartment final {
public:
    ComApartment()
        : m_result(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))
    {
    }
    ~ComApartment() { if (SUCCEEDED(m_result)) CoUninitialize(); }
    bool ready() const noexcept { return SUCCEEDED(m_result); }

private:
    HRESULT m_result{E_FAIL};
};

template <typename T>
using ComPtr = std::unique_ptr<T, void (*)(T *)>;

template <typename T>
ComPtr<T> adoptCom(T *value)
{
    return ComPtr<T>(value, [](T *pointer) { if (pointer) pointer->Release(); });
}
#endif

} // namespace

bool NativeFileExplorerShell::supportsNativeActions() const noexcept
{
#if defined(Q_OS_WIN)
    return true;
#else
    return false;
#endif
}

domain::AppError NativeFileExplorerShell::openFile(const QString &canonicalPath)
{
#if defined(Q_OS_WIN)
    const HINSTANCE result = ShellExecuteW(nullptr, L"open",
        reinterpret_cast<LPCWSTR>(canonicalPath.utf16()), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(result) > 32) return {};
    return domain::AppError(domain::ErrorCategory::Platform);
#else
    Q_UNUSED(canonicalPath)
    return domain::AppError(domain::ErrorCategory::CapabilityUnavailable);
#endif
}

domain::AppError NativeFileExplorerShell::recycleFile(const QString &canonicalPath)
{
#if defined(Q_OS_WIN)
    ComApartment apartment;
    if (!apartment.ready()) return domain::AppError(domain::ErrorCategory::Platform);
    IShellItem *rawItem = nullptr;
    HRESULT result = SHCreateItemFromParsingName(
        reinterpret_cast<LPCWSTR>(canonicalPath.utf16()), nullptr, IID_PPV_ARGS(&rawItem));
    if (FAILED(result)) return domain::AppError(domain::ErrorCategory::NotFound);
    auto item = adoptCom(rawItem);

    IFileOperation *rawOperation = nullptr;
    result = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&rawOperation));
    if (FAILED(result)) return domain::AppError(domain::ErrorCategory::Platform);
    auto operation = adoptCom(rawOperation);
    // Require recycling: ALLOWUNDO alone permits permanent deletion when the
    // destination cannot use the Recycle Bin. Do not offer that fallback.
    result = operation->SetOperationFlags(FOF_NOCONFIRMATION | FOF_SILENT
        | FOF_NOERRORUI | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD | FOFX_EARLYFAILURE);
    if (FAILED(result)) return domain::AppError(domain::ErrorCategory::Platform);
    result = operation->DeleteItem(item.get(), nullptr);
    if (FAILED(result)) return domain::AppError(domain::ErrorCategory::Platform);
    result = operation->PerformOperations();
    if (FAILED(result)) return domain::AppError(domain::ErrorCategory::Platform);
    BOOL aborted = FALSE;
    result = operation->GetAnyOperationsAborted(&aborted);
    if (FAILED(result) || aborted) return domain::AppError(domain::ErrorCategory::Platform);
    return {};
#else
    Q_UNUSED(canonicalPath)
    return domain::AppError(domain::ErrorCategory::CapabilityUnavailable);
#endif
}

} // namespace something::platform
