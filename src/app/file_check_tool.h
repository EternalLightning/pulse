// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <windows.h>
#include <cstdint>

namespace pulse {
struct AppState;
namespace ui { struct WindowViewModel; struct HitTestResult; }
constexpr UINT WM_FILE_CHECK_RESULT = WM_APP + 84;
bool TickFileCheck(AppState& state, uint64_t now, bool animate);
void PopulateFileCheck(const AppState& state, ui::WindowViewModel& vm);
void FocusFileCheckPath(AppState& state, const ui::HitTestResult& hit);
void LayoutFileCheckEditor(AppState& state);
bool SyncFileCheckEdit(AppState& state, HWND edit);
void UpdateFileCheckEditorFont(const AppState& state);
void ActivateFileCheck(AppState& state, const ui::HitTestResult& hit);
void ApplyFileCheck(AppState& state, WPARAM identity);
void CloseFileCheck(const AppState& state);
}
