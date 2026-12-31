// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_runtime.h"
#include "about_info.h"
#include "duplicate_scan.h"
#include "home_quick_access_ui.h"
#include "index_volume_badge.h"
#include "link_creation_tool.h"
#include "file_check_tool.h"
#include "pulse_version.h"
#include "settings_transfer_ui.h"
#include "shortcut_settings_ui.h"
#include "system_ctx_model.h"
#include "../common/localization.h"
#include "settings_content_encoding.h"

#include <algorithm>

namespace pulse {
namespace {
using I = l10n::StringId;

void FillContentIndex(AppState& s, ui::WindowViewModel& vm) {
    const auto config = s.contentSearch.GetConfig();
    const int encoding = app::ContentEncodingSelection(config);
    vm.settings_content_encoding = encoding >= 0 && encoding < static_cast<int>(app::kContentEncodingLabels.size())
        ? l10n::Get(app::kContentEncodingLabels[encoding]) : l10n::Pick(L"多种编码", L"Mixed encodings");
    const auto status = s.contentSearch.GetStatus();
    vm.settings_content_paused = status.paused;
    vm.settings_content_instant = s.contentSearch.InstantMode();
    if (vm.settings_content_instant) {
        vm.settings_content_summary = l10n::Get(I::ContentInstantReady);
    } else {
        wchar_t summary[160]{};
        swprintf_s(summary, l10n::Get(I::SettingsContentSummaryFormat).c_str(),
            static_cast<unsigned long long>(config.roots.size()), static_cast<unsigned long long>(status.indexed_files));
        vm.settings_content_summary = summary;
    }
    vm.settings_content_folders.reserve(config.roots.size());
    for (const auto& root : config.roots) {
        auto& folder = vm.settings_content_folders.emplace_back();
        folder.path = root.path;
        if (vm.settings_content_instant) {
            folder.status = vm.settings_content_summary;
            continue;
        }
        const auto it = std::find_if(status.root_status.begin(), status.root_status.end(),
            [&](const auto& current) { return current.path == root.path; });
        const bool found = it != status.root_status.end();
        folder.error = found ? it->error != 0 || !it->available : status.error != 0;
        folder.status = l10n::Get(folder.error ? I::SettingsUnavailable :
            status.paused ? I::ContentIndexPaused :
            !found || it->indexing ? I::ContentIndexBuilding : I::ContentIndexReady);
        if (found && it->error) folder.status += L" (" + std::to_wstring(it->error) + L")";
    }
}

void FillIndexSettings(AppState& s, ui::WindowViewModel& vm) {
    FillContentIndex(s, vm);
    vm.settings_index_status = s.index.Status();
    vm.settings_index_migrating = s.settings.migration_pending();
    if (s.shot.active) {
        wchar_t simulated[2]{};
        if (GetEnvironmentVariableW(L"PULSE_TEST_INDEX_MIGRATING", simulated, 2) == 1 &&
            simulated[0] == L'1') vm.settings_index_migrating = true;
    }
    if (vm.settings_index_migrating)
        vm.settings_index_status = l10n::Get(I::IndexMigrating);
    vm.settings_index_path = s.index.IndexPath();
    if (vm.settings_index_path.empty()) vm.settings_index_path = s.settings.index_storage_path();
    vm.settings_index_storage_status = s.settings.index_storage_error();
    if (!vm.settings_index_service && vm.settings_index_storage_status.empty() && !s.settings.index_pending_path().empty())
        vm.settings_index_storage_status = l10n::Get(I::StorageNextStartup) + s.settings.index_pending_path();
    if (!vm.settings_index_service && !s.settings.index_storage_error().empty())
        vm.settings_index_status = s.settings.index_storage_error();
    vm.settings_index_excluded_paths = s.index.ExcludedPaths();
    const auto volumes = s.index.Volumes();
    vm.settings_index_volumes.reserve(volumes.size());
    for (const auto& volume : volumes) {
        auto& row = vm.settings_index_volumes.emplace_back();
        row.id = volume.id;
        row.title = volume.label.empty()
            ? l10n::Get(I::LocalDisk) : volume.label;
        if (!volume.mount_point.empty()) {
            row.title += L" (" + volume.mount_point.substr(0, 2) + L")";
        }
        row.detail = volume.file_system.empty() ? L"NTFS" : volume.file_system;
        row.detail += L"  " + l10n::Get(volume.kind == index::VolumeKind::Removable
            ? I::RemovableDisk : I::FixedDisk);
        const bool policy_excluded = volume.kind != index::VolumeKind::Fixed;
        if (volume.indexed_items && volume.enabled && !policy_excluded) {
            wchar_t count[64]{};
            swprintf_s(count, l10n::Get(I::ItemsCountFormat).c_str(),
                       static_cast<int>(volume.indexed_items));
            row.detail += L"  ";
            row.detail += count;
        }
        row.state = volume.kind == index::VolumeKind::Removable
            ? l10n::Get(I::IndexRemovableExcluded) : volume.kind == index::VolumeKind::Other
            ? l10n::Get(I::IndexDeviceUnavailable) : volume.state;
        row.badge_kind = policy_excluded ? ui::fluent::BadgeKind::Neutral : app::IndexVolumeBadgeKind(volume);
        row.checked = volume.enabled && !policy_excluded;
        row.enabled = vm.settings_index_service && volume.supported && !policy_excluded;
        row.pending = s.settings.VolumePending(volume.id);
        row.progress = policy_excluded ? 0 : volume.progress;
    }
    const auto roots = s.networkIndex.Roots();
    vm.settings_network_roots.reserve(roots.size());
    for (const auto& root : roots)
        vm.settings_network_roots.push_back({root.path, root.error, root.state, root.online, root.building});
    if (s.shot.active && vm.settings_network_roots.empty()) {
        ui::NetworkRootRowView row;
        row.path = L"\\\\fileserver\\projects\\设计资料";
        row.state = L"已同步 128,420 项";
        row.online = true;
        vm.settings_network_roots.push_back(std::move(row));
    }
}

void FillMenuSettings(AppState& s, ui::WindowViewModel& vm) {
    const auto& prefs = s.ctxMenuPrefs;
    vm.settings_items.reserve(prefs.seen.size() + app::kBuiltinMenuItemCount);
    for (const auto& item : prefs.seen)
        vm.settings_items.push_back({item.key, prefs.ItemEnabled(item.key, item.category, item.from_com)});
    vm.settings_builtin_first = vm.settings_items.size();
    for (int i = 0; i < app::kBuiltinMenuItemCount; ++i) {
        const auto item = static_cast<app::BuiltinMenuItem>(i);
        vm.settings_items.push_back({std::wstring(app::BuiltinMenuKey(item)), prefs.BuiltinItemEnabled(item)});
    }
    vm.settings_builtin_hidden = prefs.builtin_hidden;
    vm.settings_context_tab = s.settings.ContextTab();
    for (int surface = 0; surface < static_cast<int>(app::BuiltinMenuSurface::Count); ++surface)
        vm.settings_builtin_order[surface] = prefs.BuiltinOrder(static_cast<app::BuiltinMenuSurface>(surface));
    if (s.settings.menu_drag_live()) {
        vm.settings_menu_drag = s.settings.menu_drag_item();
        vm.settings_menu_drag_pos = s.settings.menu_drag_pos();
        vm.settings_menu_drag_grab = s.settings.menu_drag_grab();
    }
}

void FillStartupSettings(AppState& s, ui::WindowViewModel& vm) {
    vm.settings_storage_pending = s.settings.migration_pending();
    vm.settings_configuration_path = s.settings.configuration_path();
    vm.settings_configuration_status = s.settings.configuration_storage_error();
    if (vm.settings_configuration_status.empty() && !s.settings.configuration_pending_path().empty())
        vm.settings_configuration_status = l10n::Get(I::StorageNextStartup) + s.settings.configuration_pending_path();
    if (!s.settings.error().empty()) vm.settings_configuration_status = s.settings.error();
    const auto transfer = GetSettingsTransferView();
    vm.settings_transfer_busy = transfer.busy;
    vm.settings_transfer_pending = transfer.pending;
    vm.settings_transfer_status = l10n::Get(transfer.busy ? I::SettingsTransferring :
        transfer.pending ? I::SettingsTransferPending : I::SettingsTransferDesc);
}
} // namespace

void FillSettingsView(AppState& s, const app::Tab& tab, ui::WindowViewModel& vm) {
    std::wstring kind, page;
    if (!app::ParsePulsePath(tab.current_path, &kind, &page) || kind != L"settings") return;

    vm.settings_open = true;
    vm.settings_page = app::SettingsController::PageFromName(page);
    if (vm.status.status_text.empty()) vm.status.status_text = l10n::Get(I::Settings);
    const auto& prefs = s.appPrefs;
    vm.settings_scroll = s.settings.scroll();
    vm.settings_terminal_shell = static_cast<int>(prefs.terminal_shell);
    vm.settings_terminal_display = prefs.terminal_display;
    vm.settings_launch_on_startup = prefs.launch_on_startup;
    vm.settings_text_compare = prefs.text_compare_enabled;
    vm.settings_close_last_tab_window = prefs.close_last_tab_window;
    vm.settings_keep_running = prefs.keep_running_on_close;
    vm.settings_show_hidden_files = prefs.show_hidden_files;
    vm.settings_show_protected_os_files = prefs.show_protected_os_files;
    vm.settings_search_pinyin = prefs.search_pinyin;
    vm.settings_global_search_enabled = prefs.global_search_enabled;
    vm.settings_global_search_capturing = s.settings.global_search_hotkey_capturing();
    vm.settings_global_search_hotkey = s.settings.GlobalSearchHotkeyText();
    vm.settings_global_search_error = s.settings.global_search_error();
    vm.settings_expanded = s.settingsExpanded;
    const auto theme = s.EffectiveThemeMode();
    vm.settings_theme = theme == ui::ThemeMode::Light ? 1 : theme == ui::ThemeMode::Dark ? 2 : 0;
    vm.settings_open_folders = prefs.open_folders_in_pulse;
    vm.settings_take_over_win_e = prefs.take_over_win_e;
    vm.settings_take_over_this_pc = prefs.take_over_this_pc;
    vm.settings_explorer_takeover = prefs.experimental_explorer_takeover;
    vm.settings_file_dialog_takeover = prefs.foreground_file_dialog_takeover;
    vm.settings_file_dialog_bridge = prefs.file_dialog_bridge_registered;
    vm.settings_system_pending = s.systemIntegration.pending();
    vm.settings_system_status = vm.settings_system_pending
        ? l10n::Get(I::SettingsSystemApplying) : s.systemIntegration.error();
    if (!vm.settings_system_pending && vm.settings_system_status.empty() &&
        (vm.settings_open_folders || vm.settings_take_over_win_e || vm.settings_take_over_this_pc) &&
        !(vm.settings_open_folders && vm.settings_take_over_win_e && vm.settings_take_over_this_pc))
        vm.settings_system_status = l10n::Get(I::SettingsDefaultManagerPartial);
    vm.settings_blank_click_go_back = prefs.blank_click_go_back;
    vm.settings_lock_window_size = prefs.lock_window_size;
    vm.settings_new_tab_home = prefs.new_tab_home;
    vm.settings_external_open_mode = static_cast<int>(prefs.external_open_mode);
    vm.settings_change_tracking = prefs.change_tracking_enabled;
    vm.settings_change_days = prefs.change_tracking_days;
    vm.settings_row_height = prefs.row_height;
    vm.settings_text_render = prefs.text_render;
    vm.settings_language = prefs.language == L"zh-CN" ? 1
        : prefs.language == L"en-US" ? 2 : 0;
    wchar_t version_text[128]{};
    swprintf_s(version_text,
        l10n::Get(I::VersionFormat).c_str(), PULSE_VERSION_STRING);
    vm.settings_version = version_text;
    vm.settings_diagnostics_exporting = s.settings.diagnostics_pending();
    vm.settings_show_performance = prefs.show_status_performance;
    vm.settings_index_error = s.settings.error();
    if (vm.settings_page == 1 || vm.settings_page == 3) {
        vm.settings_index_service = s.index.Connected() && s.index.ServiceMode();
        vm.settings_index_installed = s.settings.service_installed();
    }

    switch (vm.settings_page) {
    case 0: {
        vm.settings_accent_hex = prefs.accent_rgb;
        if (vm.settings_accent_hex.empty()) {
            const auto color = s.accentColor;
            const auto channel = [](float value) {
                return static_cast<unsigned>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
            };
            wchar_t hex[8]{};
            swprintf_s(hex, L"%02X%02X%02X", channel(color.r), channel(color.g), channel(color.b));
            vm.settings_accent_hex = hex;
        }
        vm.settings_accent_system = prefs.accent_follow_system;
        break;
    }
    case 1: FillIndexSettings(s, vm); break;
    case 2: FillMenuSettings(s, vm); break;
    case 3:
        vm.settings_about_rows = app::BuildAboutRows(vm.settings_index_service, vm.settings_index_installed, s.scale);
        break;
    case 4: PopulateDuplicateSettings(s, vm); break;
    case 5: {
        auto& system_context = s.settings.SystemCtx();
        system_context.SetNotifyWindow(s.hwnd);
        system_context.SetPulseHidden(s.ctxMenuPrefs.HiddenCatalogKeys());
        system_context.EnsureLoaded();
        vm.settings_sysctx = system_context.View();
        break;
    }
    case 8: FillStartupSettings(s, vm); break;
    case 10:
        app::PopulateShortcutSettings(vm, prefs, s.settings.shortcut_filter());
        vm.settings_shortcut_filter_focused = s.shortcut_filter_edit && GetFocus() == s.shortcut_filter_edit;
        for (auto& row : vm.settings_shortcuts) row.recording = row.command == s.settings.shortcut_capture();
        break;
    case 11: app::PopulateHomeQuickAccessSettings(vm, prefs); break;
    case 13: PopulateFileCheck(s, vm); break;
    case 12: PopulateLinkCreationView(s, vm); break;
    }

    const auto& input = s.settings_input;
    if (input.tab == tab.network_identity && input.page == s.settings.page()) {
        if (input.keyboard && GetFocus() == s.hwnd) {
            vm.settings_focus_region = input.focus.region;
            vm.settings_focus_index = input.focus.index;
            vm.settings_focus_sub_index = input.focus.sub_index;
            vm.settings_focus_key = input.focus.path;
        }
        vm.settings_pressed_region = input.pressed.region;
        vm.settings_pressed_index = input.pressed.index;
        vm.settings_pressed_sub_index = input.pressed.sub_index;
        vm.settings_pressed_bounds = input.pressed.control_bounds;
    }
}

} // namespace pulse
