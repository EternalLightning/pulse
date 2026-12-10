// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "single_instance_coordinator.h"
#include "default_file_manager.h"

namespace pulse::app {
namespace {

constexpr wchar_t kMutexName[] = L"Local\\Pulse.Singleton";
constexpr wchar_t kWindowClass[] = L"PulseMainWindow";
constexpr ULONG_PTR kOpenPathMessage = 0x50554C53; // 'PULS'
constexpr ULONG_PTR kArchiveShellMessage = 0x50554C41; // 'PULA'
constexpr size_t kMaxArchiveShellPayloadChars = kMaxLaunchPathChars + 16;

bool ForwardLaunchData(ULONG_PTR message, std::wstring& payload, DWORD timeout_ms) {
    HWND hwnd = nullptr;
    for (int i = 0; i < 50 && !hwnd; ++i) {
        hwnd = FindWindowW(kWindowClass, nullptr);
        if (!hwnd) Sleep(50);
    }
    if (!hwnd) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid) AllowSetForegroundWindow(pid);
    COPYDATASTRUCT data{};
    data.dwData = message;
    data.cbData = static_cast<DWORD>((payload.size() + 1) * sizeof(wchar_t));
    data.lpData = payload.data();
    DWORD_PTR result = 0;
    return SendMessageTimeoutW(hwnd, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                               SMTO_ABORTIFHUNG | SMTO_BLOCK, timeout_ms, &result) != 0 &&
           result != FALSE;
}

std::optional<std::wstring_view> DecodeLaunchData(const COPYDATASTRUCT* data, ULONG_PTR message, size_t max_chars) {
    if (!data || data->dwData != message || !data->lpData || data->cbData < sizeof(wchar_t) ||
        data->cbData % sizeof(wchar_t) != 0) return std::nullopt;
    const size_t chars = data->cbData / sizeof(wchar_t);
    if (chars > max_chars) return std::nullopt;
    const auto* text = static_cast<const wchar_t*>(data->lpData);
    const std::wstring_view payload(text, chars - 1);
    if (text[chars - 1] != L'\0' || payload.find(L'\0') != std::wstring_view::npos) return std::nullopt;
    return payload;
}

} // namespace

SingleInstanceCoordinator::~SingleInstanceCoordinator() {
    Release();
}

SingleInstanceCoordinator::AcquireResult SingleInstanceCoordinator::Acquire(
    std::wstring_view mutex_name) {
    if (mutex_) return AcquireResult::Primary;
    const std::wstring name = mutex_name.empty() ? kMutexName : std::wstring(mutex_name);
    SetLastError(ERROR_SUCCESS);
    HANDLE mutex = CreateMutexW(nullptr, TRUE, name.c_str());
    if (!mutex) return AcquireResult::Failed;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return AcquireResult::Existing;
    }
    mutex_ = mutex;
    return AcquireResult::Primary;
}

void SingleInstanceCoordinator::Release() {
    if (!mutex_) return;
    ReleaseMutex(mutex_);
    CloseHandle(mutex_);
    mutex_ = nullptr;
}

bool SingleInstanceCoordinator::ForwardOpenPath(const std::wstring& path,
                                                DWORD timeout_ms) const {
    std::wstring prepared;
    return PrepareOpenPath(path, prepared) && ForwardLaunchData(kOpenPathMessage, prepared, timeout_ms);
}

bool SingleInstanceCoordinator::ForwardArchiveShellAction(const ArchiveShellRequest& request,
                                                           DWORD timeout_ms) const {
    if (!ParseArchiveShellRequest(request.action, request.path)) return false;
    std::wstring payload = request.action + L'\n' + request.path;
    return ForwardLaunchData(kArchiveShellMessage, payload, timeout_ms);
}

bool SingleInstanceCoordinator::PrepareOpenPath(const std::wstring& path,
                                               std::wstring& prepared) {
    prepared.clear();
    if (path.size() >= kMaxLaunchPathChars || path.find(L'\0') != std::wstring::npos)
        return false;
    if (path.empty() || IsThisPcArgument(path) || path.starts_with(L"pulse:")) {
        prepared = path;
        return true;
    }
    // Resolve relative and drive-relative names before IPC loses the caller's CWD.
    std::wstring unquoted = path;
    if (unquoted.size() >= 2 && unquoted.front() == L'"' && unquoted.back() == L'"')
        unquoted = unquoted.substr(1, unquoted.size() - 2);
    wchar_t full[kMaxLaunchPathChars]{};
    const DWORD length = GetFullPathNameW(unquoted.c_str(), ARRAYSIZE(full), full, nullptr);
    if (!length || length >= ARRAYSIZE(full)) return false;
    prepared.assign(full, length);
    return true;
}

bool SingleInstanceCoordinator::DecodeOpenPath(const COPYDATASTRUCT* data,
                                               std::wstring& path) {
    path.clear();
    const auto payload = DecodeLaunchData(data, kOpenPathMessage, kMaxLaunchPathChars);
    if (!payload) return false;
    path.assign(*payload);
    return true;
}

std::optional<ArchiveShellRequest> SingleInstanceCoordinator::DecodeArchiveShellAction(const COPYDATASTRUCT* data) {
    const auto payload = DecodeLaunchData(data, kArchiveShellMessage, kMaxArchiveShellPayloadChars);
    if (!payload) return std::nullopt;
    const auto separator = payload->find(L'\n');
    if (separator == std::wstring_view::npos) return std::nullopt;
    return ParseArchiveShellRequest(payload->substr(0, separator), payload->substr(separator + 1));
}

const wchar_t* SingleInstanceCoordinator::WindowClassName() noexcept {
    return kWindowClass;
}

ULONG_PTR SingleInstanceCoordinator::OpenPathMessageId() noexcept {
    return kOpenPathMessage;
}

ULONG_PTR SingleInstanceCoordinator::ArchiveShellMessageId() noexcept {
    return kArchiveShellMessage;
}

} // namespace pulse::app
