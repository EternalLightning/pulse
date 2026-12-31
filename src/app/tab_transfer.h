// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <windows.h>
#include <cstddef>

namespace pulse {
struct AppState;
namespace app { struct LayoutTab; }

enum class TabDropKind { Cancel, Insert, JoinGroup, Split, Detach, Transfer, JoinPanes };
struct TabDrop {
    TabDropKind kind = TabDropKind::Cancel;
    int index = -1; // insertion boundary or split target in the original strip
    int group = 0;
    float line = -1;
    HWND window = nullptr;
    const app::LayoutTab* target = nullptr;
};
TabDrop ResolveExternalTabDrop(AppState& source, size_t index, POINT screen_point);
bool CommitExternalTabDrop(AppState& source, size_t index, POINT screen_point, const TabDrop& drop);


bool IsWindowTransferDesktopSurface(HWND hwnd);
// A covered point has a real top-level window above the desktop, even when
// that window is not a Pulse transfer target.
AppState* WindowTransferTargetAtPoint(AppState& source, POINT screen_point, bool& covered,
                                       bool ignore_source = false);
void BeginWindowCaptionTransfer(HWND hwnd);
bool EndWindowCaptionTransfer(HWND hwnd);
void CancelWindowCaptionTransfer(HWND hwnd);
bool TransferLayoutTab(AppState& source, size_t index, AppState& destination,
                       bool close_empty_source = true,
                       bool replace_destination_starter = false);
bool TransferPane(AppState& source, size_t pane_index, AppState& destination,
                  size_t source_layout_index = static_cast<size_t>(-1),
                  bool replace_destination_starter = false);
bool CanSplitLayoutTabs(const AppState& state, size_t source, size_t target);
bool SplitLayoutTabs(AppState& state, size_t source, size_t target, bool stacked);
bool TransferLayoutTabIntoPaneArea(AppState& source, size_t index, AppState& destination);
bool TryTransferLayoutTabAtScreenPoint(AppState& source, size_t index, POINT screen_point);
bool TryMergeWindowAtScreenPoint(AppState& source, POINT screen_point);
bool TryTransferPaneAtScreenPoint(AppState& source, size_t layout_index,
                                 size_t pane_index, POINT screen_point);
} // namespace pulse
