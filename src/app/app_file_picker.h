// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../ui/file_picker_dialog.h"

namespace pulse {
struct AppState;

namespace app {
struct AppPrefs;
void ApplyFilePickerPreferences(ui::FilePickerSpec& spec, const AppPrefs& prefs);
}

bool PickPulsePath(AppState& state, HWND owner, ui::FilePickerSpec spec, std::wstring& path,
                   const std::function<bool(const std::wstring&)>& validate = {},
                   bool resolve_shortcut = true);
std::vector<std::wstring> PickArchiveInputs(AppState& state, HWND owner, const std::wstring& initial_path);
} // namespace pulse
