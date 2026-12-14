// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <windows.h>
#include <cstdint>

namespace pulse {
namespace ui { struct HitTestResult; struct WindowViewModel; }
struct AppState;

constexpr UINT WM_LINK_CREATION_RESULT = WM_APP + 82;
void PopulateLinkCreationView(AppState& state, ui::WindowViewModel& vm);
bool IsLinkMigrationTask(const AppState& state, uint64_t task_id);
void ActivateLinkCreationControl(AppState& state, const ui::HitTestResult& hit);
void FocusLinkCreationPath(AppState& state, const ui::HitTestResult& hit);
void LayoutLinkCreationEditor(AppState& state);
bool SyncLinkCreationEdit(AppState& state, HWND edit);
void ApplyLinkCreationResults(AppState& state, WPARAM identity);
void UpdateLinkCreationEditorFont(const AppState& state);
void CloseLinkCreation(const AppState& state);
}
