// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_input.h — Pointer, keyboard, marquee, and drag/drop input.
#pragma once
#include "app_runtime.h"

namespace pulse {
bool CancelWindowTransferDrag(AppState& s);
void CancelTabClosePress(AppState& s);
bool HandleBrowserNavigation(AppState& s, LPARAM command);
bool HandleDetailsPreviewPointer(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleMouseMove(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleMouseLeave(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleLButtonDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleLButtonDblClk(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleLButtonUp(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleMiddleClick(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleCaptureChanged(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleRButtonDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleRButtonUp(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleMouseWheel(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
LRESULT HandleKeyDown(AppState* s, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
bool UpdateSplitterDrag(AppState& s, int mx, int my);
void ClearDropFeedback(AppState& s);
std::wstring BaseName(const std::wstring& path);
bool PointOnPaneHeader(const AppState& s, const ui::WindowViewModel& vm,
                              int pane_index, float x, float y);
void HandleHeaderDropResult(AppState& s);
DWORD ResolveDropTarget(AppState& s, const std::vector<std::wstring>& sources,
                               POINT pt, DWORD key_state, DWORD allowed, DWORD preferred = 0);
std::wstring ResolveVirtualDropTarget(AppState& s, POINT pt, DWORD key_state,
                                     DWORD allowed, DWORD preferred);
DWORD DropExecute(AppState& s, const std::vector<std::wstring>& sources,
                         POINT pt, DWORD key_state, DWORD allowed, DWORD preferred);
std::vector<std::wstring> SelectedFileDragPaths(const app::Tab& tab);
void StartDragOut(AppState& s, int button = VK_LBUTTON);
float MaxScrollForActivePane(AppState& s, ui::PaneViewModel* out = nullptr);
void ClampScroll(AppState& s);
void EnsureRowVisible(AppState& s, app::Tab& tab, int index, bool animate = false);
bool PointInList(const AppState& s, int mx, int my);
void ResetMarquee(AppState& s);
void ApplyMarqueeSelection(AppState& s);
void HandleListRowClick(AppState& s, int index, bool ctrl, bool shift);
void FinishListRowClick(AppState& s);
void CancelPendingListRowClick(AppState& s);
void ReceiveDetailsAttributeResult(AppState& s, WPARAM identity);
void CancelRenameClick(AppState& s);
bool PointInHitItemName(AppState& s, const ui::WindowViewModel& vm,
                               const ui::HitTestResult& hit, float x, float y);
void CancelScrollAnimation(AppState& s);
void StartSmoothScroll(AppState& s, float delta);
void UpdateSmoothScroll(AppState& s);
void StartSidebarFold(AppState& s, int section);
bool TickSidebarFolds(AppState& s, ULONGLONG now);
} // namespace pulse
