// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <windows.h>
#include "../ui/shortcut_settings_model.h"
#include "command_shortcut.h"
#include <span>
#include <string_view>
#include <vector>

namespace pulse::ui { struct WindowViewModel; }
namespace pulse::app {
struct AppPrefs;
std::vector<CommandShortcutOverride> ShortcutBindingsFor(const AppPrefs& prefs);
void LoadShortcutBindings(AppPrefs& prefs);
std::vector<ui::ShortcutSettingsRow> BuildShortcutSettingsRows(
    std::span<const CommandShortcutOverride> overrides, std::wstring_view filter);
void PopulateShortcutSettings(ui::WindowViewModel& vm, const AppPrefs& prefs, std::wstring_view filter);
}
namespace pulse {
struct AppState;
void LayoutShortcutFilter(AppState& state);
bool SyncShortcutFilter(AppState& state, HWND edit);
bool CaptureShortcutKey(AppState& state, unsigned key, unsigned modifiers);
void HandleShortcutSettingsAction(AppState& state, int action, int command);
}
