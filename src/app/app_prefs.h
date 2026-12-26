// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_prefs.h — General app settings (startup, close-to-tray).
#pragma once
#include "folder_view_prefs.h"
#include "command_shortcut.h"
#include "toolbar_program.h"
#include "../model/home_quick_access.h"
#include "../ui/panel_metrics.h"
#include "../ui/toolbar_layout.h"
#include "../ops/terminal_shell.h"
#include "../model/terminal_preferences.h"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace pulse::app {

enum class ExternalOpenMode { ReuseOpenedLocation = 0, Tab = 1, NewWindow = 2 };

struct AppPrefs {
    static constexpr int kDefaultTerminalPanelWidth = static_cast<int>(ui::kTerminalWidthDip);

    bool persist = true;
    bool launch_on_startup = false;
    ops::TerminalShell terminal_shell = ops::TerminalShell::WindowsPowerShell;
    std::wstring terminal_pwsh_path;
    model::TerminalPreferences terminal_display;
    int terminal_panel_width = kDefaultTerminalPanelWidth;
    bool close_last_tab_window = true;
    bool keep_running_on_close = false;
    bool open_folders_in_pulse = false;
    bool take_over_win_e = false;
    bool take_over_this_pc = false;
    bool experimental_explorer_takeover = false;
    bool foreground_file_dialog_takeover = false;
    bool file_dialog_bridge_registered = false; // Read from this user's Shell registration.
    bool verify_copies = false;
    bool show_status_performance = false;
    bool text_compare_enabled = true;
    bool show_pinned_tab_names = true;
    bool vertical_tabs = false;
    bool new_tab_home = true;
    model::HomeQuickAccessPrefs home_quick_access;
    ExternalOpenMode external_open_mode = ExternalOpenMode::ReuseOpenedLocation;
    // Details list presentation.
    bool list_smart_date = true;
    bool list_zebra_rows = true;
    bool list_size_bar = false;
    bool auto_folder_size = true;
    int image_folder_view = 1; // Details, large icons, extra large icons, photos
    // 0 folders first, 1 follow the sort direction, 2 mixed with files
    int folder_sort_mode = 0;
    FolderViewPrefs folder_views;
    bool search_pinyin = false;
    bool global_search_enabled = false;
    uint32_t global_search_modifiers = 1; // MOD_ALT
    uint32_t global_search_key = 32; // VK_SPACE
    std::vector<CommandShortcutOverride> command_shortcuts;
    // Stable command IDs: New menu, Cut, Copy, Paste, Rename, Delete, Properties.
    std::vector<int> toolbar_order{ui::kDefaultToolbarOrder.begin(), ui::kDefaultToolbarOrder.end()};
    std::vector<ToolbarProgram> toolbar_programs;
    bool show_hidden_files = false;
    // Hidden + system attributes; File Explorer keeps these behind a separate option.
    bool show_protected_os_files = false;
    bool blank_click_go_back = false;
    bool change_tracking_enabled = false;
    int change_tracking_days = 7;
    // system / zh-CN / en-US
    int theme_mode = -1; // legacy session theme, or 0 system / 1 light / 2 dark
    std::wstring language = L"system";
    // none / acrylic-material / mica / mica-alt  (legacy dwm-blur → acrylic)
    std::wstring window_effect = L"mica-alt";
    std::wstring background_image;
    bool lock_window_size = false;
    int wallpaper_visibility = 50; // 0..100 percent of image visibility
    int wallpaper_blur = 1; // image mode blur: 0 off, 1 light, 2 strong
    int row_height = 34; // file-list row height in DIPs (24..48)
    int text_render = 0; // 0 auto, 1 sharp, 2 smooth
    int vertical_tabs_width = 0; // DIPs, zero follows window width
    int sidebar_width = 224; // DIPs
    bool address_search_current = false;
    bool address_search_content = false;
    bool staging_tray_enabled = true;
    // Empty = theme default, or Windows when explicitly selected.
    std::wstring accent_rgb;
    bool accent_follow_system = false;
    // Tag colors the user added via the custom color dialog (0xRRGGBB),
    // appended after the seven Finder defaults in the swatch strip.
    std::vector<uint32_t> custom_tag_colors;
    int duplicate_scan_scope = 0; // 0 folder, 1 drive, 2 all local disks
    std::wstring duplicate_scan_folder;
    std::wstring duplicate_scan_drive;
    // Version that last ran with these prefs; drives the one-time "updated" toast.
    bool had_file = false; // runtime only: app.json existed when Load() ran

    void ResetToDefaults();
    bool Load(int legacy_terminal_panel_width = kDefaultTerminalPanelWidth);
    bool Save() const;
    void ScheduleSave(uint64_t now);
    uint64_t SaveDeadline() const { return save_due_; }
    void SaveIfDue(uint64_t now);
    std::wstring ToJson() const;
    bool FromJson(const std::wstring& json, int legacy_terminal_panel_width = kDefaultTerminalPanelWidth);

    // HKCU Run key is the source of truth; call after Load() and on toggle.
    bool ReadLaunchOnStartup() const;
    bool ApplyLaunchOnStartup(bool on);

    // Detect the legacy Directory/Drive registration for migration.
    bool ReadFolderOpen() const;

    bool StoreBackgroundImage(const std::wstring& source_path);
    void ClearBackgroundImage();

private:
    bool saves_enabled_ = true;
    mutable uint64_t save_due_ = 0;
};

bool ParseAccentRgb(const std::wstring& text, uint32_t& rgb) noexcept;
bool ParseAccentInput(const std::wstring& text, uint32_t& rgb) noexcept;
bool ParseWallpaperVisibility(std::wstring_view text, int& percent) noexcept;

} // namespace pulse::app
