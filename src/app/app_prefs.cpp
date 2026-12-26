// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_prefs.cpp — Persist general settings; sync 开机自启 with the Run key.
#include "app_prefs.h"
#include "app_prefs_save.h"
#include "context_menu.h"
#include "default_file_manager.h"
#include "session.h"
#include "startup_launch.h"
#include "../ui/panel_metrics.h"
#include "../common/json_utils.h"
#include "../common/user_storage.h"
#include "../common/utf8_file.h"
#include <windows.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <cwctype>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "shell32.lib")

namespace pulse::app {
namespace {

constexpr const wchar_t* kRunKey =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr const wchar_t* kRunValue = L"Pulse";

std::wstring ExePath() {
    std::wstring path(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!n || n >= path.size()) return {};
    path.resize(n);
    return path;
}

std::wstring ReadStartupCommand() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS)
        return {};
    std::wstring command(32768, L'\0');
    DWORD bytes = static_cast<DWORD>(command.size() * sizeof(wchar_t));
    DWORD type = 0;
    const LSTATUS result = RegQueryValueExW(key, kRunValue, nullptr, &type,
        reinterpret_cast<BYTE*>(command.data()), &bytes);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ) ||
        bytes % sizeof(wchar_t) != 0) return {};
    command.resize(bytes / sizeof(wchar_t));
    if (!command.empty() && command.back() == L'\0') command.pop_back();
    if (command.find(L'\0') != std::wstring::npos) return {};
    return command;
}

enum class SaveState { Clean, Submitted, Failed, Reported, Blocked, BlockedReported };
std::atomic<SaveState> save_state{SaveState::Clean};

class AppPrefsWriter {
public:
    bool WriteNow(const std::wstring& directory, const AppPrefs& prefs) {
        const std::lock_guard write_lock(write_mutex_);
        // Do not let an older queued snapshot run after the final save, even
        // if the file is locked at shutdown and becomes writable later.
        {
            const std::lock_guard queue_lock(queue_mutex_);
            if (pending_ && pending_->directory == directory) pending_.reset();
        }
        const bool saved = Write(directory, prefs);
        const std::lock_guard queue_lock(queue_mutex_);
        if (!pending_) {
            if (saved) save_state = SaveState::Clean;
            else if (save_state == SaveState::Submitted) save_state = SaveState::Failed;
        }
        return saved;
    }

    void SetWriteHook(void (*hook)()) {
        const std::lock_guard write_lock(write_mutex_);
        before_write_ = hook;
    }

    void Submit(std::wstring directory, const AppPrefs& prefs) {
        PendingSave snapshot{std::move(directory), prefs};
        const std::lock_guard lock(queue_mutex_);
        if (!thread_.joinable())
            thread_ = std::jthread([this](std::stop_token stop) { Run(stop); });
        pending_ = std::move(snapshot);
        save_state = SaveState::Submitted;
        wake_.notify_one();
    }

private:
    struct PendingSave {
        std::wstring directory;
        AppPrefs prefs;
    };

    bool Write(const std::wstring& directory, const AppPrefs& prefs) noexcept {
        try {
            if (before_write_) before_write_();
            CreateDirectoryW(directory.c_str(), nullptr);
            return WriteUtf8FileAtomic(directory + L"\\app.json", prefs.ToJson());
        } catch (...) {
            return false;
        }
    }

    void Run(std::stop_token stop) {
        for (;;) {
            {
                std::unique_lock lock(queue_mutex_);
                if (!wake_.wait(lock, stop, [&] { return pending_.has_value(); })) return;
            }
            const std::lock_guard write_lock(write_mutex_);
            std::optional<PendingSave> snapshot;
            {
                const std::lock_guard queue_lock(queue_mutex_);
                snapshot.swap(pending_);
            }
            if (snapshot) {
                const bool saved = Write(snapshot->directory, snapshot->prefs);
                const std::lock_guard queue_lock(queue_mutex_);
                auto expected = SaveState::Submitted;
                if (!pending_) save_state.compare_exchange_strong(expected,
                    saved ? SaveState::Clean : SaveState::Failed);
            }
        }
    }

    std::mutex write_mutex_;
    std::mutex queue_mutex_;
    std::condition_variable_any wake_;
    std::optional<PendingSave> pending_;
    void (*before_write_)() = nullptr;
    std::jthread thread_;
};

AppPrefsWriter& PrefsWriter() {
    static AppPrefsWriter writer;
    return writer;
}

void DeleteStoredWallpapers(const std::wstring& dir) {
    static constexpr const wchar_t* kExt[] = {
        L".jpg", L".jpeg", L".png", L".bmp", L".webp", L".jfif", L".img"
    };
    for (const wchar_t* ext : kExt)
        DeleteFileW((dir + L"\\wallpaper" + ext).c_str());
}

bool SamePath(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

} // namespace

bool TakeAppPrefsSaveFailure() noexcept {
    auto state = save_state.load();
    if (state == SaveState::Blocked)
        return save_state.compare_exchange_strong(state, SaveState::BlockedReported);
    return state == SaveState::Failed && save_state.compare_exchange_strong(state, SaveState::Reported);
}

bool HasUncommittedAppPrefs() noexcept {
    return save_state != SaveState::Clean;
}

bool AppPrefsSaveBlocked() noexcept {
    const auto state = save_state.load();
    return state == SaveState::Blocked || state == SaveState::BlockedReported;
}

void SetAppPrefsWriteHookForTesting(void (*hook)()) {
    PrefsWriter().SetWriteHook(hook);
}

void AppPrefs::ResetToDefaults() {
    // Reset all settings together, preserving the current storage policy and pending save.
    AppPrefs defaults;
    defaults.persist = persist;
    defaults.had_file = had_file;
    defaults.save_due_ = save_due_;
    *this = std::move(defaults);
}

std::wstring AppPrefs::ToJson() const {
    std::wstring out;
    out.reserve(3072);
    out = L"{\n  \"version\":7";
    auto key = [&](std::wstring_view name) {
        out += L",\n  \"";
        out += name;
        out += L"\":";
    };
    auto flag = [&](std::wstring_view name, bool value) {
        key(name);
        out += value ? L"true" : L"false";
    };
    auto number = [&](std::wstring_view name, auto value) {
        key(name);
        out += std::to_wstring(value);
    };
    auto string = [&](std::wstring_view name, const std::wstring& value) {
        key(name);
        json::AppendQuoted(value, out);
    };

    flag(L"launch_on_startup", launch_on_startup);
    number(L"terminal_shell", static_cast<int>(terminal_shell));
    string(L"terminal_pwsh_path", terminal_pwsh_path);
    string(L"terminal_font_family", terminal_display.font_family);
    number(L"terminal_font_size", terminal_display.font_size);
    flag(L"terminal_follow_directory", terminal_display.follow_directory);
    number(L"terminal_panel_width", terminal_panel_width);
    flag(L"close_last_tab_window", close_last_tab_window);
    flag(L"keep_running_on_close", keep_running_on_close);
    flag(L"open_folders_in_pulse", open_folders_in_pulse);
    flag(L"take_over_win_e", take_over_win_e);
    flag(L"take_over_this_pc", take_over_this_pc);
    flag(L"experimental_explorer_takeover", experimental_explorer_takeover);
    flag(L"foreground_file_dialog_takeover", foreground_file_dialog_takeover);
    flag(L"verify_copies", verify_copies);
    flag(L"show_status_performance", show_status_performance);
    flag(L"text_compare_enabled", text_compare_enabled);
    flag(L"show_pinned_tab_names", show_pinned_tab_names);
    flag(L"vertical_tabs", vertical_tabs);
    flag(L"new_tab_home", new_tab_home);
    number(L"external_open_mode", static_cast<int>(external_open_mode));
    flag(L"list_smart_date", list_smart_date);
    flag(L"list_zebra_rows", list_zebra_rows);
    flag(L"list_size_bar", list_size_bar);
    flag(L"auto_folder_size", auto_folder_size);
    number(L"image_folder_view", image_folder_view);
    number(L"folder_sort_mode", folder_sort_mode >= 0 && folder_sort_mode <= 2 ? folder_sort_mode : 0);
    flag(L"show_hidden_files", show_hidden_files);
    flag(L"show_protected_os_files", show_protected_os_files);
    flag(L"search_pinyin", search_pinyin);
    flag(L"global_search_enabled", global_search_enabled);
    number(L"global_search_modifiers", global_search_modifiers);
    number(L"global_search_key", global_search_key);
    out += L",\n  \"command_shortcuts\":[";
    for (size_t i = 0; i < command_shortcuts.size(); ++i) {
        const auto& [command, shortcut] = command_shortcuts[i];
        if (i) out += L',';
        out += L"{\"command\":";
        out += std::to_wstring(command);
        out += L",\"key\":";
        out += std::to_wstring(shortcut.key);
        out += shortcut.ctrl ? L",\"ctrl\":true" : L",\"ctrl\":false";
        out += shortcut.shift ? L",\"shift\":true" : L",\"shift\":false";
        out += shortcut.alt ? L",\"alt\":true}" : L",\"alt\":false}";
    }
    out += L"],\n  \"toolbar_order\":[";
    for (size_t i = 0; i < toolbar_order.size(); ++i) {
        if (i) out += L',';
        out += std::to_wstring(toolbar_order[i]);
    }
    out += L"],\n  \"toolbar_programs\":[";
    for (size_t i = 0; i < toolbar_programs.size(); ++i) {
        const auto& program = toolbar_programs[i];
        if (i) out += L',';
        out += L"{\"command\":";
        out += std::to_wstring(program.command);
        out += L",\"path\":";
        json::AppendQuoted(program.path, out);
        out += L'}';
    }
    out += L']';
    flag(L"blank_click_go_back", blank_click_go_back);
    flag(L"change_tracking_enabled", change_tracking_enabled);
    number(L"change_tracking_days", change_tracking_days == 1 || change_tracking_days == 3 ? change_tracking_days : 7);
    number(L"theme_mode", theme_mode);
    string(L"language", language);
    string(L"window_effect", window_effect);
    string(L"background_image", background_image);
    flag(L"lock_window_size", lock_window_size);
    number(L"row_height", row_height);
    number(L"text_render", text_render >= 0 && text_render <= 2 ? text_render : 0);
    number(L"vertical_tabs_width", vertical_tabs_width);
    number(L"sidebar_width", sidebar_width);
    number(L"address_search_current", address_search_current);
    number(L"address_search_content", address_search_content);
    flag(L"staging_tray_enabled", staging_tray_enabled);
    number(L"wallpaper_visibility", wallpaper_visibility);
    number(L"wallpaper_blur", wallpaper_blur);
    string(L"accent_rgb", accent_rgb);
    number(L"accent_follow_system", accent_follow_system);
    out += L",\n  \"custom_tag_colors\":[";
    for (size_t i = 0; i < custom_tag_colors.size(); ++i) {
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", custom_tag_colors[i] & 0x00FFFFFFu);
        if (i) out += L',';
        out += L'"';
        out += hex;
        out += L'"';
    }
    out += L']';
    number(L"duplicate_scan_scope", duplicate_scan_scope);
    string(L"duplicate_scan_folder", duplicate_scan_folder);
    string(L"duplicate_scan_drive", duplicate_scan_drive);
    out += L",\n  \"home_quick_access\":{\"hidden\":";
    out += std::to_wstring(home_quick_access.hidden & model::kHomeQuickAccessHiddenMask);
    out += L",\"folders\":[";
    for (size_t i = 0; i < home_quick_access.folders.size(); ++i) {
        if (i) out += L',';
        json::AppendQuoted(home_quick_access.folders[i], out);
    }
    out += L"]}";
    folder_views.AppendJson(out);
    out += L"\n}\n";
    return out;
}

bool AppPrefs::FromJson(const std::wstring& json, int legacy_terminal_panel_width) {
    const pulse::json::Document doc(json);
    if (!doc.Is(pulse::json::Kind::Object)) return false;
    saves_enabled_ = true;
    folder_views.ReadJson(doc);
    launch_on_startup = pulse::json::ExtractBool(doc, L"launch_on_startup", false);
    const int shell = pulse::json::ExtractInt(doc, L"terminal_shell", 0);
    terminal_shell = shell >= 0 && shell <= static_cast<int>(ops::TerminalShell::PowerShell7)
        ? static_cast<ops::TerminalShell>(shell) : ops::TerminalShell::WindowsPowerShell;
    terminal_pwsh_path = pulse::json::ExtractString(doc, L"terminal_pwsh_path");
    terminal_display.font_family = pulse::json::ExtractString(doc, L"terminal_font_family");
    if (terminal_display.font_family.size() > 128 || terminal_display.font_family.find(L'\0') != std::wstring::npos)
        terminal_display.font_family.clear();
    using Display = model::TerminalPreferences;
    const int size = pulse::json::ExtractInt(doc, L"terminal_font_size", Display::kDefaultSize);
    terminal_display.font_size = size >= Display::kMinSize && size <= Display::kMaxSize ? size : Display::kDefaultSize;
    terminal_display.follow_directory = pulse::json::ExtractBool(doc, L"terminal_follow_directory", true);
    const int width = pulse::json::ExtractInt(doc, L"terminal_panel_width", legacy_terminal_panel_width);
    terminal_panel_width = width >= static_cast<int>(ui::kDetailsMinWidthDip) &&
        width <= static_cast<int>(ui::kPanelWidthMaxDip) ? width : legacy_terminal_panel_width;
    close_last_tab_window = pulse::json::ExtractBool(doc, L"close_last_tab_window", true);
    keep_running_on_close = pulse::json::ExtractBool(doc, L"keep_running_on_close", false);
    open_folders_in_pulse = pulse::json::ExtractBool(doc, L"open_folders_in_pulse", false);
    take_over_win_e = pulse::json::ExtractBool(doc, L"take_over_win_e", false);
    take_over_this_pc = pulse::json::ExtractBool(doc, L"take_over_this_pc", false);
    experimental_explorer_takeover = pulse::json::ExtractBool(doc, L"experimental_explorer_takeover", false);
    foreground_file_dialog_takeover = pulse::json::ExtractBool(doc, L"foreground_file_dialog_takeover", false);
    verify_copies = pulse::json::ExtractBool(doc, L"verify_copies", false);
    show_status_performance = pulse::json::ExtractBool(doc, L"show_status_performance", false);
    text_compare_enabled = pulse::json::ExtractBool(doc, L"text_compare_enabled", true);
    show_pinned_tab_names = pulse::json::ExtractBool(doc, L"show_pinned_tab_names", true);
    vertical_tabs = pulse::json::ExtractBool(doc, L"vertical_tabs", false);
    new_tab_home = pulse::json::ExtractBool(doc, L"new_tab_home", true);
    home_quick_access = {};
    if (const auto* home = doc.Find(L"home_quick_access"); home && home->kind == pulse::json::Kind::Object) {
        const int hidden = pulse::json::Int(home->Find(L"hidden"));
        home_quick_access.hidden = hidden >= 0 ? static_cast<uint32_t>(hidden) & model::kHomeQuickAccessHiddenMask : 0;
        if (const auto* folders = home->Find(L"folders"); folders && folders->kind == pulse::json::Kind::Array) {
            for (const auto& folder : folders->children)
                if (folder.kind == pulse::json::Kind::String) home_quick_access.AddFolder(folder.text);
        }
    }
    const int external_mode = pulse::json::ExtractInt(doc, L"external_open_mode", 0);
    external_open_mode = external_mode >= 0 && external_mode <= 2
        ? static_cast<ExternalOpenMode>(external_mode) : ExternalOpenMode::ReuseOpenedLocation;
    list_smart_date = pulse::json::ExtractBool(doc, L"list_smart_date", true);
    list_zebra_rows = pulse::json::ExtractBool(doc, L"list_zebra_rows", true);
    list_size_bar = pulse::json::ExtractBool(doc, L"list_size_bar", false);
    auto_folder_size = pulse::json::ExtractBool(doc, L"auto_folder_size", true);
    image_folder_view = pulse::json::ExtractInt(doc, L"image_folder_view", 1);
    if (image_folder_view < 0 || image_folder_view > 3) image_folder_view = 1;
    folder_sort_mode = pulse::json::ExtractInt(doc, L"folder_sort_mode", 0);
    if (folder_sort_mode < 0 || folder_sort_mode > 2) folder_sort_mode = 0;
    search_pinyin = pulse::json::ExtractBool(doc, L"search_pinyin", false);
    global_search_enabled = pulse::json::ExtractBool(doc, L"global_search_enabled", false);
    const int modifiers = pulse::json::ExtractInt(doc, L"global_search_modifiers", 1);
    const int key = pulse::json::ExtractInt(doc, L"global_search_key", 32);
    global_search_modifiers = modifiers > 0 && modifiers <= 15 ? static_cast<uint32_t>(modifiers) : 1;
    global_search_key = key > 0 && key <= 254 ? static_cast<uint32_t>(key) : 32;
    command_shortcuts.clear();
    if (const auto* entries = doc.Find(L"command_shortcuts"); entries && entries->kind == pulse::json::Kind::Array) {
        for (const auto& entry : entries->children) {
            if (entry.kind != pulse::json::Kind::Object) continue;
            const int command = pulse::json::Int(entry.Find(L"command"));
            const int shortcut_key = pulse::json::Int(entry.Find(L"key"), -1);
            if (command <= 0 || command >= 6000 || shortcut_key < 0 ||
                (shortcut_key > 254 && !IsMouseGesture(static_cast<unsigned>(shortcut_key))) ||
                std::any_of(command_shortcuts.begin(), command_shortcuts.end(),
                    [=](const auto& existing) { return existing.command == command; })) continue;
            command_shortcuts.push_back({command, {static_cast<unsigned>(shortcut_key),
                pulse::json::Bool(entry.Find(L"ctrl")), pulse::json::Bool(entry.Find(L"shift")),
                pulse::json::Bool(entry.Find(L"alt"))}});
            if (command_shortcuts.size() >= 256) break;
        }
    }
    toolbar_programs.clear();
    if (const auto* entries = doc.Find(L"toolbar_programs"); entries && entries->kind == pulse::json::Kind::Array) {
        for (const auto& entry : entries->children) {
            if (entry.kind != pulse::json::Kind::Object) continue;
            const int command = pulse::json::Int(entry.Find(L"command"));
            auto path = pulse::json::String(entry.Find(L"path"));
            if (command < kToolbarProgramCommandFirst || command >= kToolbarProgramCommandEnd ||
                !IsToolbarProgramPath(path) || FindToolbarProgram(toolbar_programs, command)) continue;
            toolbar_programs.push_back({command, std::move(path)});
            if (toolbar_programs.size() >= 64) break;
        }
    }
    toolbar_order.assign(ui::kDefaultToolbarOrder.begin(), ui::kDefaultToolbarOrder.end());
    if (const auto* entries = doc.Find(L"toolbar_order"); entries && entries->kind == pulse::json::Kind::Array) {
        toolbar_order.clear();
        for (const auto& entry : entries->children) {
            const int command = pulse::json::Int(&entry);
            if (((command > 0 && command < 6000) || FindToolbarProgram(toolbar_programs, command)) &&
                std::find(toolbar_order.begin(), toolbar_order.end(), command) == toolbar_order.end())
                toolbar_order.push_back(command);
            if (toolbar_order.size() >= 64) break;
        }
        constexpr std::array old_default{186, 2, 3, 4, 6, 5, 7, 306};
        constexpr std::array previous_default{186, 2, 3, 4, 6, 5750, 5, 7, 306};
        constexpr std::array previous_terminal_default{186, 2, 3, 4, 6, 5750, 5, 7, 306, 5800};
        constexpr std::array recent_default{186, 5800, 2, 3, 4, 6, 5750, 5, 7, 306};
        const int version = pulse::json::Int(doc.Find(L"version"));
        if ((version < 5 && std::ranges::equal(toolbar_order, old_default)) ||
            (version < 6 && (std::ranges::equal(toolbar_order, previous_default) ||
                std::ranges::equal(toolbar_order, previous_terminal_default))) ||
            (version < 7 && std::ranges::equal(toolbar_order, recent_default)))
            toolbar_order.assign(ui::kDefaultToolbarOrder.begin(), ui::kDefaultToolbarOrder.end());
        if (version < 7 && toolbar_order.size() < 64 &&
            std::ranges::find(toolbar_order, CmdDetailsPanel) == toolbar_order.end()) {
            const auto create = std::ranges::find(toolbar_order, CmdNewMenu);
            toolbar_order.insert(create == toolbar_order.end() ? toolbar_order.begin() : create + 1,
                CmdDetailsPanel);
        }
    }
    std::erase_if(toolbar_programs, [&](const auto& program) {
        return std::ranges::find(toolbar_order, program.command) == toolbar_order.end();
    });
    show_hidden_files = pulse::json::ExtractBool(doc, L"show_hidden_files", false);
    show_protected_os_files = pulse::json::ExtractBool(doc, L"show_protected_os_files", false);
    blank_click_go_back = pulse::json::ExtractBool(doc, L"blank_click_go_back", false);
    change_tracking_enabled = pulse::json::ExtractBool(doc, L"change_tracking_enabled", false);
    change_tracking_days = pulse::json::ExtractInt(doc, L"change_tracking_days", 7);
    if (change_tracking_days != 1 && change_tracking_days != 3 && change_tracking_days != 7)
        change_tracking_days = 7;
    theme_mode = pulse::json::ExtractInt(doc, L"theme_mode", -1);
    if (theme_mode < -1 || theme_mode > 2) theme_mode = -1;
    language = pulse::json::ExtractString(doc, L"language", L"system");
    if (language != L"system" && language != L"zh-CN" && language != L"en-US")
        language = L"system";
    window_effect = pulse::json::ExtractString(doc, L"window_effect", L"mica-alt");
    if (window_effect == L"dwm-blur") window_effect = L"acrylic-material";
    else if (window_effect.empty()) window_effect = L"mica-alt";
    background_image = pulse::json::ExtractString(doc, L"background_image");
    lock_window_size = pulse::json::ExtractBool(doc, L"lock_window_size", false);
    row_height = pulse::json::ExtractInt(doc, L"row_height", 34);
    text_render = pulse::json::ExtractInt(doc, L"text_render", 0);
    if (text_render < 0 || text_render > 2) text_render = 0;
    vertical_tabs_width = pulse::json::ExtractInt(doc, L"vertical_tabs_width", 0);
    if (vertical_tabs_width < static_cast<int>(ui::kSidebarMinWidthDip) ||
        vertical_tabs_width > static_cast<int>(ui::kPanelWidthMaxDip)) vertical_tabs_width = 0;
    sidebar_width = pulse::json::ExtractInt(doc, L"sidebar_width", 224);
    // The stored value is the user's intent; the window caps it while drawing.
    if (sidebar_width < static_cast<int>(ui::kSidebarMinWidthDip) ||
        sidebar_width > static_cast<int>(ui::kPanelWidthMaxDip)) sidebar_width = 224;
    address_search_current = pulse::json::ExtractInt(doc, L"address_search_current", 0) != 0;
    address_search_content = pulse::json::ExtractInt(doc, L"address_search_content", 0) != 0;
    if (row_height < 24 || row_height > 48) row_height = 34;
    staging_tray_enabled = pulse::json::ExtractBool(doc, L"staging_tray_enabled", true);
    const int legacy_look = pulse::json::ExtractInt(doc, L"wallpaper_look", 1);
    const int migrated = legacy_look == 0 ? 35 : legacy_look == 2 ? 65 : 50;
    wallpaper_visibility = pulse::json::ExtractInt(doc, L"wallpaper_visibility", migrated);
    wallpaper_visibility = std::clamp(wallpaper_visibility, 0, 100);
    wallpaper_blur = pulse::json::ExtractInt(doc, L"wallpaper_blur", 1);
    if (wallpaper_blur < 0 || wallpaper_blur > 2) wallpaper_blur = 1;
    accent_rgb = pulse::json::ExtractString(doc, L"accent_rgb");
    accent_follow_system = pulse::json::ExtractInt(doc, L"accent_follow_system", 0) != 0;
    uint32_t accent_parsed = 0;
    if (!accent_rgb.empty() && ParseAccentRgb(accent_rgb, accent_parsed)) {
        wchar_t hex[8]{};
        swprintf_s(hex, L"%06X", accent_parsed);
        accent_rgb = hex;
    } else {
        accent_rgb.clear();
    }
    custom_tag_colors.clear();
    for (const std::wstring& entry :
         pulse::json::ExtractStringArray(doc, L"custom_tag_colors")) {
        const wchar_t* text = entry.c_str();
        if (*text == L'#') ++text;
        wchar_t* end = nullptr;
        const unsigned long v = wcstoul(text, &end, 16);
        if (end && *end == L'\0' && v <= 0xFFFFFFul && wcslen(text) == 6)
            custom_tag_colors.push_back(static_cast<uint32_t>(v));
    }
    duplicate_scan_scope = pulse::json::ExtractInt(doc, L"duplicate_scan_scope", 0);
    if (duplicate_scan_scope < 0 || duplicate_scan_scope > 2) duplicate_scan_scope = 0;
    duplicate_scan_folder = pulse::json::ExtractString(doc, L"duplicate_scan_folder");
    duplicate_scan_drive = pulse::json::ExtractString(doc, L"duplicate_scan_drive");
    return true;
}

bool AppPrefs::StoreBackgroundImage(const std::wstring& source_path) {
    if (source_path.empty()) return false;
    const std::wstring dir = GetPulseDataDir();
    if (dir.empty()) {
        background_image = source_path;
        return true;
    }
    const wchar_t* ext = PathFindExtensionW(source_path.c_str());
    std::wstring dest = dir + L"\\wallpaper";
    dest += (ext && ext[0]) ? ext : L".img";
    if (!SamePath(source_path, dest)) {
        DeleteStoredWallpapers(dir);
        if (!CopyFileW(source_path.c_str(), dest.c_str(), FALSE)) {
            background_image = source_path;
            return true;
        }
    }
    background_image = dest;
    return true;
}

void AppPrefs::ClearBackgroundImage() {
    const std::wstring dir = GetPulseDataDir();
    if (!dir.empty() && !background_image.empty()) {
        const std::wstring prefix = dir + L"\\wallpaper";
        if (background_image.size() >= prefix.size() &&
            CompareStringOrdinal(background_image.c_str(), static_cast<int>(prefix.size()),
                                 prefix.c_str(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL) {
            DeleteFileW(background_image.c_str());
        }
    }
    background_image.clear();
}

bool AppPrefs::ReadLaunchOnStartup() const {
    return !ReadStartupCommand().empty();
}

bool AppPrefs::ApplyLaunchOnStartup(bool on) {
    if (!persist) { launch_on_startup = on; return true; }
    HKEY key = nullptr;
    const LSTATUS opened = on
        ? RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr)
        : RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key);
    if (!on && opened == ERROR_FILE_NOT_FOUND) { launch_on_startup = false; return true; }
    if (opened != ERROR_SUCCESS) return false;
    LONG st = ERROR_SUCCESS;
    if (on) {
        const std::wstring exe = ExePath();
        if (exe.empty()) { RegCloseKey(key); return false; }
        const std::wstring cmd = StartupCommandLine(exe);
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (st == ERROR_SUCCESS) launch_on_startup = on;
    return st == ERROR_SUCCESS;
}

namespace {
std::wstring ReadLegacyFolderCommand(const wchar_t* cls) {
    const std::wstring path = std::wstring(L"Software\\Classes\\") + cls + L"\\shell\\open\\command";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return {};
    wchar_t command[32768]{};
    DWORD bytes = sizeof(command) - sizeof(wchar_t), type = 0;
    const LSTATUS result = RegQueryValueExW(key, nullptr, nullptr, &type,
        reinterpret_cast<BYTE*>(command), &bytes);
    RegCloseKey(key);
    return result == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ) ? command : L"";
}
}

bool AppPrefs::ReadFolderOpen() const {
    const std::wstring exe = ExePath();
    return DefaultManagerCommandIsOurs(ReadLegacyFolderCommand(L"Directory"), exe) &&
        DefaultManagerCommandIsOurs(ReadLegacyFolderCommand(L"Drive"), exe);
}
bool ParseAccentRgb(const std::wstring& text, uint32_t& rgb) noexcept {
    const wchar_t* p = text.c_str();
    if (!p || !*p) return false;
    if (*p == L'#') ++p;
    if (wcslen(p) != 6) return false;
    for (int i = 0; i < 6; ++i) {
        if (!iswxdigit(p[i])) return false;
    }
    wchar_t* end = nullptr;
    const unsigned long v = wcstoul(p, &end, 16);
    if (!end || *end != L'\0' || v > 0xFFFFFFul) return false;
    rgb = static_cast<uint32_t>(v);
    return true;
}

bool ParseAccentInput(const std::wstring& text, uint32_t& rgb) noexcept {
    if (ParseAccentRgb(text, rgb)) return true;
    const wchar_t* p = text.c_str();
    unsigned channel[3]{};
    for (int i = 0; i < 3; ++i) {
        while (*p == L' ' || *p == L'\t') ++p;
        if (*p < L'0' || *p > L'9') return false;
        unsigned value = 0;
        do {
            value = value * 10 + static_cast<unsigned>(*p++ - L'0');
            if (value > 255) return false;
        } while (*p >= L'0' && *p <= L'9');
        channel[i] = value;
        while (*p == L' ' || *p == L'\t') ++p;
        if (i < 2) { if (*p++ != L',') return false; }
    }
    if (*p != L'\0') return false;
    rgb = (channel[0] << 16) | (channel[1] << 8) | channel[2];
    return true;
}

bool ParseWallpaperVisibility(std::wstring_view text, int& percent) noexcept {
    if (text.empty()) return false;
    if (text.back() == L'%') text.remove_suffix(1);
    if (text.empty()) return false;
    int value = 0;
    for (wchar_t ch : text) {
        if (ch < L'0' || ch > L'9') return false;
        value = value * 10 + (ch - L'0');
        if (value > 100) return false;
    }
    percent = value;
    return true;
}

bool AppPrefs::Load(int legacy_terminal_panel_width) {
    saves_enabled_ = false;
    save_due_ = 0;
    had_file = false;
    terminal_panel_width = legacy_terminal_panel_width;
    const std::wstring dir = GetPulseDataDir();
    if (dir.empty()) {
        launch_on_startup = ReadLaunchOnStartup();
        return false;
    }
    std::wstring json;
    const auto path = dir + L"\\app.json";
    const DWORD attrs = GetFileAttributesW(path.c_str());
    const DWORD error = attrs == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    const bool missing = attrs == INVALID_FILE_ATTRIBUTES &&
        (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND);
    had_file = attrs != INVALID_FILE_ATTRIBUTES;
    const bool loaded = ReadUtf8File(path, json) && FromJson(json, legacy_terminal_panel_width);
    saves_enabled_ = loaded || missing;
    const std::wstring startup_command = ReadStartupCommand();
    launch_on_startup = !startup_command.empty();
    if (persist && launch_on_startup && StartupCommandNeedsRepair(startup_command, ExePath()))
        ApplyLaunchOnStartup(true);
    // Association state and legacy repair run in SystemIntegration's background worker.
    return loaded;
}

bool AppPrefs::Save() const {
    if (!persist) return true;
    if (!saves_enabled_) return false;
    const auto directory = storage::ConfigurationRoot();
    if (directory.empty() || !PrefsWriter().WriteNow(directory, *this)) return false;
    save_due_ = 0;
    return true;
}

void AppPrefs::ScheduleSave(uint64_t now) {
    constexpr uint64_t kSaveDelayMs = 150;
    if (!persist) return;
    if (!saves_enabled_) {
        if (!AppPrefsSaveBlocked()) save_state = SaveState::Blocked;
        return;
    }
    if (!save_due_) save_due_ = now + kSaveDelayMs;
}

void AppPrefs::SaveIfDue(uint64_t now) {
    if (!save_due_ || now < save_due_) return;
    save_due_ = 0;
    if (!persist || !saves_enabled_) return;
    try {
        auto directory = storage::ConfigurationRoot();
        if (!directory.empty()) {
            PrefsWriter().Submit(std::move(directory), *this);
            return;
        }
    } catch (...) {}
    save_state = SaveState::Failed;
}

} // namespace pulse::app
