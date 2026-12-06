// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once

#include <windows.h>
#include <objidl.h>
#include <tlhelp32.h>
#include <wrl/implements.h>
#include <algorithm>
#include <cwctype>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace pulse::ui {

class PreviewServerLifetime {
    struct CloseHandle {
        void operator()(HANDLE handle) const { ::CloseHandle(handle); }
    };
    using Process = std::unique_ptr<void, CloseHandle>;

    struct Server {
        DWORD pid;
        Process process;
    };
    struct Shared {
        std::mutex mutex;
        unsigned previews = 0;
        std::vector<Server> servers;
        PTP_TIMER exit_timer = nullptr;
        ULONGLONG exit_deadline = 0;
    };

    struct WindowScan {
        DWORD pid;
        HWND idle_window = nullptr;
        int idle_rank = 0;
        bool ambiguous = false;
        bool in_use = false;
        bool our_overlay = false;
        bool unloading = false;
    };

    static Shared& Servers() {
        // A retired preview apartment can still return during process shutdown.
        static auto* state = new Shared;
        return *state;
    }

    static bool ClassIs(HWND window, std::wstring_view expected) {
        wchar_t name[64]{};
        return GetClassNameW(window, name, ARRAYSIZE(name)) > 0 && name == expected;
    }

    static BOOL CALLBACK FindForeignChild(HWND window, LPARAM context) {
        auto& scan = *reinterpret_cast<WindowScan*>(context);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid != scan.pid || !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE)) return TRUE;
        if (scan.our_overlay) scan.unloading = true;
        else scan.in_use = true;
        return FALSE;
    }

    static BOOL CALLBACK FindIdleWindow(HWND window, LPARAM context) {
        auto& scan = *reinterpret_cast<WindowScan*>(context);
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == scan.pid) {
            if (IsWindowVisible(window)) {
                scan.in_use = true;
                return FALSE;
            }
            const auto style = GetWindowLongPtrW(window, GWL_STYLE);
            const auto extended = GetWindowLongPtrW(window, GWL_EXSTYLE);
            constexpr auto frame_style = WS_CAPTION | WS_SYSMENU;
            if (!GetWindow(window, GW_OWNER) && IsWindowEnabled(window) &&
                !(extended & WS_EX_TOOLWINDOW) && (style & frame_style) == frame_style) {
                // An add-in can also create a titled, hidden top-level window.
                const int rank = 1 + (GetWindowTextLengthW(window) > 0) +
                    2 * (GetWindow(window, GW_CHILD) != nullptr);
                if (rank > scan.idle_rank) {
                    scan.idle_rank = rank;
                    scan.idle_window = window;
                    scan.ambiguous = false;
                } else if (rank == scan.idle_rank) {
                    scan.ambiguous = true;
                }
            }
            return TRUE;
        }
        scan.our_overlay = pid == GetCurrentProcessId() && ClassIs(window, L"PulsePreviewHandlerHost");
        EnumChildWindows(window, FindForeignChild, context);
        return !scan.in_use;
    }

    static bool RequestIdleExit(const Server& server) {
        if (WaitForSingleObject(server.process.get(), 0) != WAIT_TIMEOUT) return true;
        WindowScan scan{server.pid};
        EnumWindows(FindIdleWindow, reinterpret_cast<LPARAM>(&scan));
        if (scan.in_use) return true;
        if (scan.unloading || !scan.idle_window || scan.ambiguous) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(scan.idle_window, &pid);
        return pid == server.pid && !IsWindowVisible(scan.idle_window) &&
            PostMessageW(scan.idle_window, WM_CLOSE, 0, 0);
    }

    static void SweepIdleServers(Shared& state) {
        std::erase_if(state.servers, RequestIdleExit);
        if (state.servers.empty()) return;
        if (GetTickCount64() >= state.exit_deadline || !state.exit_timer) {
            state.servers.clear();
            return;
        }
        // A provider can remove its child windows after Unload returns.
        LARGE_INTEGER delay{};
        delay.QuadPart = -250 * 10000;
        FILETIME due{delay.LowPart, static_cast<DWORD>(delay.HighPart)};
        SetThreadpoolTimer(state.exit_timer, &due, 0, 0);
    }

    static void CALLBACK CheckIdleServers(PTP_CALLBACK_INSTANCE, void* context, PTP_TIMER) {
        auto& state = *static_cast<Shared*>(context);
        std::lock_guard lock(state.mutex);
        if (state.previews == 0) SweepIdleServers(state);
    }

    static bool LaunchedByCom(DWORD pid) {
        const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        if (!manager) return false;
        const SC_HANDLE service = OpenServiceW(manager, L"DcomLaunch", SERVICE_QUERY_STATUS);
        SERVICE_STATUS_PROCESS status{};
        DWORD bytes = 0;
        const bool success = service && QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO,
            reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes);
        if (service) CloseServiceHandle(service);
        CloseServiceHandle(manager);
        if (!success || !status.dwProcessId) return false;

        const HANDLE raw = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (raw == INVALID_HANDLE_VALUE) return false;
        const Process snapshot(raw);
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        for (BOOL found = Process32FirstW(snapshot.get(), &entry); found;
             found = Process32NextW(snapshot.get(), &entry)) {
            if (entry.th32ProcessID == pid)
                return entry.th32ParentProcessID == status.dwProcessId;
        }
        return false;
    }

    static std::wstring RegisteredCommand(const CLSID& clsid) {
        wchar_t guid[40]{};
        if (!StringFromGUID2(clsid, guid, ARRAYSIZE(guid))) return {};
        const std::wstring key = std::wstring(L"CLSID\\") + guid + L"\\LocalServer32";
        constexpr DWORD types = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
        DWORD size = 0;
        if (RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, types,
                         nullptr, nullptr, &size) != ERROR_SUCCESS || !size || size % sizeof(wchar_t)) return {};
        std::wstring command(size / sizeof(wchar_t), L'\0');
        if (RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), nullptr, types,
                         nullptr, command.data(), &size) != ERROR_SUCCESS) return {};
        command.resize(wcslen(command.c_str()));
        return command;
    }

    bool IsRegisteredServer(HANDLE process) const {
        wchar_t image[32768]{};
        DWORD size = ARRAYSIZE(image);
        if (!QueryFullProcessImageNameW(process, 0, image, &size)) return false;
        std::wstring_view command = server_command_;
        if (command.starts_with(L'"')) command.remove_prefix(1);
        return command.size() >= size &&
            CompareStringOrdinal(command.data(), static_cast<int>(size), image,
                                 static_cast<int>(size), TRUE) == CSTR_EQUAL &&
            (command.size() == size || command[size] == L'"' || iswspace(command[size]));
    }

    void Remember(DWORD pid) {
        if (!pid || server_command_.empty() ||
            std::ranges::find(observed_pids_, pid) != observed_pids_.end()) return;
        observed_pids_.push_back(pid);
        Process process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
        if (!process) return;
        FILETIME created{}, exited{}, kernel{}, user{};
        if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user) ||
            CompareFileTime(&created, &activation_started_) < 0) return;
        if (!IsRegisteredServer(process.get()) || !LaunchedByCom(pid)) return;
        auto& state = Servers();
        std::lock_guard lock(state.mutex);
        std::erase_if(state.servers, [](const Server& server) {
            return WaitForSingleObject(server.process.get(), 0) == WAIT_OBJECT_0;
        });
        if (std::ranges::none_of(state.servers, [pid](const auto& server) { return server.pid == pid; }))
            state.servers.push_back({pid, std::move(process)});
    }

    void ObserveCall(HTASK task) {
        const auto thread_id = static_cast<DWORD>(reinterpret_cast<ULONG_PTR>(task));
        Process thread(OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, thread_id));
        if (thread) Remember(GetProcessIdOfThread(thread.get()));
    }

    static BOOL CALLBACK ObserveChildWindow(HWND window, LPARAM context) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid != GetCurrentProcessId())
            reinterpret_cast<PreviewServerLifetime*>(context)->Remember(pid);
        return TRUE;
    }

    class MessageFilter final : public Microsoft::WRL::RuntimeClass<
        Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IMessageFilter> {
    public:
        explicit MessageFilter(PreviewServerLifetime& owner) : owner_(owner) {}
        STDMETHODIMP_(DWORD) HandleInComingCall(DWORD, HTASK, DWORD, LPINTERFACEINFO) override {
            return SERVERCALL_ISHANDLED;
        }
        STDMETHODIMP_(DWORD) RetryRejectedCall(HTASK callee, DWORD, DWORD) override {
            owner_.ObserveCall(callee);
            return static_cast<DWORD>(-1);
        }
        STDMETHODIMP_(DWORD) MessagePending(HTASK callee, DWORD, DWORD) override {
            owner_.ObserveCall(callee);
            return PENDINGMSG_WAITDEFPROCESS;
        }
    private:
        PreviewServerLifetime& owner_;
    };

public:
    PreviewServerLifetime() {
        auto& state = Servers();
        std::lock_guard lock(state.mutex);
        ++state.previews;
    }

    ~PreviewServerLifetime() {
        auto& state = Servers();
        std::lock_guard lock(state.mutex);
        if (--state.previews != 0) return;
        if (state.servers.empty()) return;
        if (!state.exit_timer) state.exit_timer = CreateThreadpoolTimer(CheckIdleServers, &state, nullptr);
        state.exit_deadline = GetTickCount64() + 3000;
        SweepIdleServers(state);
    }

    PreviewServerLifetime(const PreviewServerLifetime&) = delete;
    PreviewServerLifetime& operator=(const PreviewServerLifetime&) = delete;

    void ObservePreviewWindow(HWND preview) {
        if (preview) EnumChildWindows(preview, ObserveChildWindow, reinterpret_cast<LPARAM>(this));
    }

    class Activation {
    public:
        Activation(PreviewServerLifetime& owner, const CLSID& clsid) {
            GetSystemTimePreciseAsFileTime(&owner.activation_started_);
            owner.server_command_ = RegisteredCommand(clsid);
            owner.observed_pids_.clear();
            if (owner.server_command_.empty()) return;
            filter_ = Microsoft::WRL::Make<MessageFilter>(owner);
            if (filter_ && SUCCEEDED(CoRegisterMessageFilter(filter_.Get(), &previous_))) {
                installed_ = true;
                // Give COM a pending message while the new server handles the call.
                timer_ = SetTimer(nullptr, 0, 20, nullptr);
            }
        }
        ~Activation() {
            if (timer_) KillTimer(nullptr, timer_);
            if (installed_) {
                Microsoft::WRL::ComPtr<IMessageFilter> removed;
                CoRegisterMessageFilter(previous_.Get(), &removed);
            }
        }

        Activation(const Activation&) = delete;
        Activation& operator=(const Activation&) = delete;

        void ObserveNextCall() const {
            if (installed_) PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
        }

    private:
        Microsoft::WRL::ComPtr<IMessageFilter> filter_;
        Microsoft::WRL::ComPtr<IMessageFilter> previous_;
        UINT_PTR timer_ = 0;
        bool installed_ = false;
    };

private:
    FILETIME activation_started_{};
    std::wstring server_command_;
    std::vector<DWORD> observed_pids_;
};

} // namespace pulse::ui
