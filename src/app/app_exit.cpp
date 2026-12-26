// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_exit.h"
#include "app_prefs_save.h"
#include "app_navigation.h"
#include "app_state.h"
#include "content_results_ui.h"
#include "exit_confirmation.h"
#include "../common/localization.h"
#include "../ui/file_operation_dialog.h"
#include <thread>

namespace pulse {
namespace {
bool HasPendingWindowOperations(const AppState& s) {
    return s.ops.HasPendingFileOperations() || std::any_of(s.archive_operations.begin(),
        s.archive_operations.end(), [](const AppState::ArchiveOperation& operation) {
            return !operation.done->load(std::memory_order_acquire);
        });
}

void HideAppWindow(AppState& s, bool require_tray) {
    if (require_tray) {
        AppState* owner = s.core.windows.Lookup(s.core.global_ui_owner);
        if (!owner || (!owner->tray_controller.SetVisible(true) &&
                FindWindowW(L"Shell_TrayWnd", nullptr))) return;
    }
    SuspendContentSearches(s);
    s.globalSearchWindow.Hide();
    s.quickPreview.Close();
    if (s.operationWindow) s.operationWindow->Hide();
    ShowWindow(s.hwnd, SW_HIDE);
    s.core.windows.Touch(s.hwnd);
}

void BeginWindowShutdown(AppState& s) {
    if (s.exit_requested || !s.hwnd) return;
    s.exit_requested = true;
    for (const auto& operation : s.archive_operations)
        operation.cancel->store(true, std::memory_order_release);
    SuspendContentSearches(s);
    s.globalSearchWindow.Hide();
    s.quickPreview.Close();
    s.notification_toast.Show(s.hwnd, l10n::Get(l10n::StringId::ExitExiting),
        l10n::Get(l10n::StringId::ExitStopping), true);
    const HWND hwnd = s.hwnd;
    s.exit_stop_finished = false;
    auto launch = std::make_shared<std::atomic<bool>>(false);
    try {
        s.exit_thread = std::thread([&s, hwnd, launch] {
            launch->wait(false, std::memory_order_acquire);
            s.settings.Stop();
            s.systemIntegration.Stop();
            s.ops.Stop();
            s.exit_stop_finished.store(true, std::memory_order_release);
            PostMessageW(hwnd, WM_EXIT_READY, 0, 0);
        });
        s.ops.BeginShutdown();
        launch->store(true, std::memory_order_release);
        launch->notify_one();
    } catch (...) {
        // No unsafe process termination: keep pumping the UI so this can be retried.
        s.exit_requested = false;
        s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::ExitFailed),
            l10n::Get(l10n::StringId::ExitWorkerFailed));
    }
}

bool ConfirmWindowShutdown(AppState& s, bool pending, bool background = false) {
    s.exit_confirming = true;
    const bool accepted = !pending || ui::ShowConfirmDialog(s.hwnd,
        background ? app::BackgroundCloseConfirmationSpec() : app::ExitConfirmationSpec(), s.darkMode, s.accentColor);
    s.exit_confirming = false;
    return accepted;
}
}

void RequestAppWindowClose(AppState& s) {
    if (s.exit_requested || s.exit_confirming || !s.hwnd) return;
    CancelNetworkAuthentication(s);
    if (s.core.exiting) { RequestWindowClose(s); return; }
    if (s.appPrefs.keep_running_on_close || s.appPrefs.global_search_enabled) {
        if (!s.appPrefs.keep_running_on_close &&
            !ConfirmWindowShutdown(s, HasPendingWindowOperations(s), true)) return;
        HideAppWindow(s, true);
        return;
    }
    bool another_visible_window = false;
    s.core.windows.ForEach([&](HWND hwnd, AppState& window) {
        if (hwnd != s.hwnd && !window.exit_requested && IsWindowVisible(hwnd))
            another_visible_window = true;
    });
    if (!another_visible_window) { RequestApplicationExit(s); return; }
    if (HasPendingWindowOperations(s)) {
        if (ConfirmWindowShutdown(s, true, true)) HideAppWindow(s, false);
    }
    else RequestWindowClose(s);
}

void RequestWindowClose(AppState& s) {
    if (s.exit_requested || s.exit_confirming || !s.hwnd) return;
    if (!s.core.exiting && !ConfirmWindowShutdown(s, HasPendingWindowOperations(s))) return;
    BeginWindowShutdown(s);
}

void RequestApplicationExit(AppState& s, const std::function<bool()>& before_shutdown) {
    if (s.exit_requested || s.exit_confirming || !s.hwnd) return;
    bool pending = HasPendingWindowOperations(s);
    s.core.windows.ForEach([&](HWND, AppState& window) {
        pending = pending || HasPendingWindowOperations(window);
    });
    if (!ConfirmWindowShutdown(s, pending)) return;
    if (before_shutdown && !before_shutdown()) return;
    s.core.exiting = true;
    // Each window drains its own operation callbacks while the shared UI
    // thread keeps pumping. No window bypasses its asynchronous shutdown.
    s.core.windows.ForEach([](HWND, AppState& window) { BeginWindowShutdown(window); });
    BeginWindowShutdown(s);
}

bool ShowAppPrefsSaveFailure(AppState& s) {
    if (s.appPrefs.SaveDeadline() || !IsWindowVisible(s.hwnd) || IsIconic(s.hwnd) ||
        s.core.windows.MostRecent() != &s || !app::TakeAppPrefsSaveFailure()) return false;
    const auto message = app::AppPrefsSaveBlocked()
        ? l10n::Pick(L"未能读取 app.json，已保留原文件。请检查文件内容和读取权限。",
                     L"Could not load app.json. The original file was preserved. Check its contents and permissions.")
        : l10n::Pick(L"更改已生效，但重启后可能丢失。请检查配置目录的写入权限和可用空间。",
                     L"Changes may be lost on restart. Check write access and free space in the settings folder.");
    s.notification_toast.ShowError(s.hwnd, l10n::Pick(L"无法保存设置", L"Could not save settings"), message);
    return true;
}

void SaveAppPrefsBeforeExit(AppState& s) {
    const bool changed = s.appPrefs.SaveDeadline() || app::HasUncommittedAppPrefs();
    while (!s.appPrefs.Save() && changed) {
        ui::ConfirmDialogSpec spec;
        spec.title = l10n::Pick(L"无法保存设置", L"Could not save settings");
        spec.fit_to_work_area = true;
        if (app::AppPrefsSaveBlocked()) {
            spec.message = l10n::Pick(L"未能读取 app.json，已保留原文件。最近的更改不会保存。",
                L"Could not load app.json. The original file is preserved. Recent changes will be lost.");
            spec.confirm_text = l10n::Get(l10n::StringId::TrayExit);
            spec.hide_cancel = true;
            ui::ShowConfirmDialog(s.hwnd, spec, s.darkMode, s.accentColor);
            break;
        }
        spec.message = l10n::Pick(L"直接退出可能丢失最近的更改。请检查配置目录的写入权限和可用空间，然后重试。",
            L"Exiting now may lose recent changes. Check write access and free space in the settings folder, then retry.");
        spec.confirm_text = l10n::Get(l10n::StringId::LockedItemRetry);
        spec.cancel_text = l10n::Pick(L"直接退出", L"Exit anyway");
        if (!ui::ShowConfirmDialog(s.hwnd, spec, s.darkMode, s.accentColor)) break;
    }
}

bool CompleteApplicationExit(AppState& s) {
    if (!s.exit_requested || !s.exit_stop_finished.load(std::memory_order_acquire)) return false;
    // Extraction owns a nested message loop. Let it observe cancellation and
    // unwind before destroying its AppState or joining the general I/O worker.
    if (!s.archive_operations.empty()) return false;
    if (s.exit_thread.joinable()) s.exit_thread.join();
    // The retry dialog pumps messages, including timers and WM_EXIT_READY.
    s.exit_stop_finished = false;
    // Apply final metadata/clipboard completions before the teardown snapshot,
    // even when this check ran on a timer ahead of a queued operation notification.
    SendMessageW(s.hwnd, WM_OPS_NOTIFY, 0, 0);
    if (s.core.windows.Count() == 1 && !s.isolatedTest && !s.shot.active && !s.menushot)
        SaveAppPrefsBeforeExit(s);
    DestroyWindow(s.hwnd);
    return true;
}
} // namespace pulse
