// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#include "../app/app_exit.h"
#include "../app/app_prefs_save.h"
#include "../app/app_state.h"
#include "../common/localization.h"
#include "../common/user_storage.h"
#include "../common/utf8_file.h"
#include "../common/windows_compat.h"
#include "../ui/file_operation_dialog.h"
#include "snapshot_output.h"
#include <cstdio>
#include <filesystem>
#include <memory>

namespace {
using namespace pulse;
namespace fsys = std::filesystem;

int failures = 0;

void Check(bool ok, const char* label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    failures += !ok;
}

enum class Choice { Retry, ExitAnyway, Blocked };

struct Prompt {
    HWND owner;
    Choice choice;
    fsys::path snapshot;
    HANDLE lock = INVALID_HANDLE_VALUE;
    int opened = 0;
    ULONGLONG deadline = GetTickCount64() + 10000;
};

Prompt* active = nullptr;

void CALLBACK DrivePrompt(HWND, UINT, UINT_PTR, DWORD) {
    if (!active) return;
    auto& test = *active;
    if (GetTickCount64() >= test.deadline) {
        Check(false, "exit prompt responded before timeout");
        PostQuitMessage(1);
        return;
    }
    HWND dialog = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND hwnd, LPARAM data) -> BOOL {
        wchar_t name[64]{};
        GetClassNameW(hwnd, name, ARRAYSIZE(name));
        if (!IsWindowVisible(hwnd) || wcscmp(name, L"PulseConfirmWindow") != 0) return TRUE;
        *reinterpret_cast<HWND*>(data) = hwnd;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&dialog));
    if (!dialog) return;
    if (++test.opened > 1) {
        SendMessageW(dialog, WM_KEYDOWN, VK_ESCAPE, 0);
        return;
    }
    wchar_t title[128]{};
    GetWindowTextW(dialog, title, ARRAYSIZE(title));
    Check(GetWindow(dialog, GW_OWNER) == test.owner && !IsWindowEnabled(test.owner) &&
        wcscmp(title, l10n::Pick(L"无法保存设置", L"Could not save settings")) == 0,
        "localized modal disables the correct parent");
    const bool blocked = test.choice == Choice::Blocked;
    ui::ConfirmDialogInspection info;
    RECT client{};
    GetClientRect(dialog, &client);
    const auto inspect = [&] {
        return SendMessageW(dialog, ui::kConfirmInspectMessage, 0, reinterpret_cast<LPARAM>(&info)) != 0;
    };
    Check(inspect() && info.focus == 0 && info.primary.right > info.primary.left &&
        info.primary.left >= 0 && info.primary.right <= client.right && info.primary.bottom <= client.bottom &&
        info.content.bottom <= info.primary.top && info.message.find(blocked ? L"app.json" :
            l10n::Pick(L"重试", L"retry")) != std::wstring::npos &&
        (blocked ? info.cancel.left == info.cancel.right :
            info.cancel.left >= 0 && info.cancel.right > info.cancel.left && info.cancel.right <= client.right &&
            info.cancel.bottom <= client.bottom && info.content.bottom <= info.cancel.top &&
            (info.primary.right <= info.cancel.left || info.cancel.right <= info.primary.left)),
        "prompt explains the failure and presents only available actions without overlap");
    Check(SendMessageW(dialog, ui::kConfirmSnapshotMessage, 0,
        reinterpret_cast<LPARAM>(test.snapshot.c_str())) != 0, "capture the rendered exit prompt");
    if (test.choice == Choice::Retry) {
        CloseHandle(test.lock);
        test.lock = INVALID_HANDLE_VALUE;
    } else {
        SendMessageW(dialog, WM_KEYDOWN, VK_TAB, 0);
        Check(inspect() && info.focus == (blocked ? 0 : 1), "Tab selects exit or stays on the sole action");
    }
    SendMessageW(dialog, WM_KEYDOWN, VK_RETURN, 0);
}

void RunCase(AppState& state, const fsys::path& profile, const fsys::path& output, Choice choice) {
    const bool blocked = choice == Choice::Blocked;
    state.darkMode = choice != Choice::Retry;
    l10n::SetLanguage(choice == Choice::ExitAnyway ? L"en-US" : L"zh-CN");
    const std::wstring name = blocked ? L"blocked" : choice == Choice::Retry ? L"retry" : L"exit";
    Prompt test{state.hwnd, choice, output / (name + L"-dialog.png")};
    auto& prefs = state.appPrefs;
    const auto file = (profile / L"app.json").wstring();
    const std::wstring original = blocked ? L"{broken" : LR"({"theme_mode":1})";
    if (!WriteUtf8FileAtomic(file, original)) {
        Check(false, "prepare isolated app.json");
        return;
    }
    prefs.persist = false; // Never repair startup registration in this fixture.
    const bool loaded = prefs.Load();
    prefs.persist = true;
    Check(loaded == !blocked, "load only the isolated profile");
    if (!blocked) {
        test.lock = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (test.lock == INVALID_HANDLE_VALUE) {
            Check(false, "lock fixture against atomic replacement");
            return;
        }
    }
    prefs.theme_mode = 2;
    prefs.ScheduleSave(GetTickCount64());
    prefs.SaveIfDue(prefs.SaveDeadline());
    bool shown = false;
    const auto deadline = GetTickCount64() + 3000;
    while (!(shown = ShowAppPrefsSaveFailure(state)) && GetTickCount64() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    }
    Check(shown && state.notification_toast.IsVisible() && !ShowAppPrefsSaveFailure(state) &&
        app::AppPrefsSaveBlocked() == blocked, "one toast per failure, with load protection distinguished");
    const auto theme = ui::MakeTheme(state.darkMode, state.accentColor);
    auto* dc = state.compositor.Dc();
    dc->BeginDraw();
    dc->Clear(theme.bg);
    state.notification_toast.Draw(state.compositor, theme, 1.0f, false);
    const auto bounds = state.notification_toast.Bounds();
    Check(SUCCEEDED(dc->EndDraw()) && bounds.left >= 0 && bounds.right > bounds.left &&
        bounds.right <= state.compositor.Width() && bounds.bottom <= state.compositor.Height() &&
        bench::SaveSnapshot(state.compositor, output / (name + L"-toast.png")), "capture bounded error toast");

    active = &test;
    const auto timer = SetTimer(nullptr, 0, 100, DrivePrompt);
    if (timer) {
        SaveAppPrefsBeforeExit(state);
        KillTimer(nullptr, timer);
    }
    active = nullptr;
    if (test.lock != INVALID_HANDLE_VALUE) CloseHandle(test.lock);
    Check(test.opened == 1 && IsWindowEnabled(state.hwnd), "exactly one prompt and owner restored after dismissal");
    std::wstring saved;
    app::AppPrefs restored;
    if (choice == Choice::Retry) {
        Check(ReadUtf8File(file, saved) && restored.FromJson(saved) && restored.theme_mode == 2 &&
            !app::HasUncommittedAppPrefs(), "unlock and press Enter to commit the latest settings");
    } else {
        Check(ReadUtf8File(file, saved) && saved == original && app::HasUncommittedAppPrefs(),
            "exit without overwriting the last valid or protected file");
    }
}
} // namespace

int main() {
    using namespace pulse;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto id = std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto desktop = CreateDesktopW((L"PulsePrefs-" + id).c_str(), nullptr, nullptr, 0, GENERIC_ALL, nullptr);
    if (!desktop || !SetThreadDesktop(desktop)) {
        std::printf("[BLOCKED] private desktop unavailable, no UI opened (error %lu)\n", GetLastError());
        return 2;
    }
    compat::EnableDpiAwareness();
    if (FAILED(OleInitialize(nullptr))) return 2;
    const auto output = fsys::absolute(L"bench_data") / (L"prefs-failure-" + id);
    const auto profile = output / L"profile";
    if (!fsys::create_directories(profile)) return 2;
    std::printf("Snapshots in bench_data/prefs-failure-%ls\n", id.c_str());
    storage::OverrideDefaultRootForTesting(profile.wstring());
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    auto state = std::make_unique<AppState>();
    state->isolatedTest = true;
    state->places.persist = state->ctxMenuPrefs.persist = state->searchHistory.persist = false;
    state->hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP, L"STATIC", L"Pulse preferences fixture",
        WS_POPUP | WS_VISIBLE, 40, 40, 680, 360, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!state->hwnd || !state->compositor.Init(state->hwnd)) return 2;
    state->core.windows.Add(state->hwnd, state.get());
    state->compositor.RecreateTextFormats(1.0f);
    state->accentColor = D2D1::ColorF(0x0078D4);
    state->notification_toast.SetMotionEnabled(false);
    for (auto choice : {Choice::Retry, Choice::ExitAnyway, Choice::Blocked})
        RunCase(*state, profile, output, choice);
    state->core.windows.Remove(state->hwnd);
    state->compositor.Shutdown();
    DestroyWindow(state->hwnd);
    state->hwnd = nullptr;
    state.reset();
    storage::OverrideDefaultRootForTesting(L"");
    bool cleaned = true;
    for (const auto& path : {profile / L"app.json", profile / L"storage-locations.lock", profile}) {
        std::error_code error;
        const bool removed = fsys::remove(path, error);
        if (error || (!removed && path == profile)) {
            std::printf("Cleanup failed for %ls (error %d)\n", path.c_str(), error.value());
            cleaned = false;
        }
    }
    Check(cleaned, "remove only the isolated preferences fixture");
    OleUninitialize();
    return failures ? 1 : 0;
}
