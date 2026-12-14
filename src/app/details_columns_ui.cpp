// SPDX-License-Identifier: Apache-2.0
#include "app_ui_schedule.h"
#include "details_columns_ui.h"
#include "app_commands.h"
#include "app_hosted_edit.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "../ui/details_column_menu.h"

namespace pulse {
namespace {
app::Tab* ColumnTab(AppState& s, int pane_index) {
    auto* pane = PaneAtSlot(s, pane_index);
    return pane ? pane->ActiveTab() : nullptr;
}

app::Tab* ResizeTab(AppState& s) {
    const auto& resize = s.columnResize;
    auto* tab = ColumnTab(s, resize.pane);
    return tab && tab->network_identity == resize.tab && tab->navigation_revision == resize.navigation_revision &&
        tab->view_mode_revision == resize.view_mode_revision ? tab : nullptr;
}

ui::MainRenderer::ColumnWidths Widths(app::Tab& tab) {
    return {tab.details_column_dividers, tab.PathColumnDividers(), tab.details_columns};
}
}

void BeginColumnResize(AppState& s, const ui::WindowViewModel& vm, const ui::HitTestResult& hit, float x) {
    if (hit.pane_index < 0 || hit.pane_index >= static_cast<int>(vm.pane_slots.size())) return;
    const auto* tab = ColumnTab(s, hit.pane_index);
    if (!tab) return;
    const auto& slot = vm.pane_slots[static_cast<size_t>(hit.pane_index)];
    auto drag = s.renderer.BeginColumnResize(s.renderer.PaneBodyBounds(slot.pane, slot.rect), slot.pane, hit.index, x);
    if (!drag.Active()) return;
    s.columnResize = {drag, hit.pane_index, tab->network_identity, tab->navigation_revision, tab->view_mode_revision};
    s.hoverRegion = static_cast<int>(ui::HitTestResult::ColumnDivider);
    s.hoverControlIndex = hit.index;
    s.hoverPaneIndex = hit.pane_index;
    SetCapture(s.hwnd);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void MoveColumnResize(AppState& s, float x) {
    auto& drag = s.columnResize.drag;
    if (!drag.Active() || drag.last_x == x) return;
    auto* tab = ResizeTab(s);
    if (!tab) return EndColumnResize(s);
    s.renderer.ResizeColumn(drag, x, Widths(*tab));
    if (s.renameIndex >= 0) LayoutRenameOverlay(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void EndColumnResize(AppState& s) {
    const auto& drag = s.columnResize.drag;
    if (!drag.Active()) return;
    if (drag.moved && drag.mode != ui::MainRenderer::ColumnResize::Mode::Paths) {
        if (auto* tab = ResizeTab(s)) RememberFolderColumns(s, *tab);
    }
    s.columnResize = {};
    if (GetCapture() == s.hwnd) ReleaseCapture();
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void AutoFitColumn(AppState& s, const ui::WindowViewModel& vm, const ui::HitTestResult& hit) {
    EndColumnResize(s);
    if (hit.pane_index < 0 || hit.pane_index >= static_cast<int>(vm.pane_slots.size())) return;
    auto* tab = ColumnTab(s, hit.pane_index);
    if (!tab) return;
    const auto& slot = vm.pane_slots[static_cast<size_t>(hit.pane_index)];
    s.renderer.AutoFitColumn(s.renderer.PaneBodyBounds(slot.pane, slot.rect), slot.pane, hit.index, Widths(*tab));
    if (!slot.pane.HasPathColumn()) RememberFolderColumns(s, *tab);
    if (s.renameIndex >= 0) LayoutRenameOverlay(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowDetailsColumnsMenu(AppState& s, POINT point, int pane_index) {
    auto* pane = PaneAtSlot(s, pane_index);
    auto* tab = pane ? pane->ActiveTab() : nullptr;
    if (!tab || !EnsureMenu(s)) return;
    ui::PaneViewModel vm;
    FillAppPaneViewModel(s, vm, *pane);
    if (vm.HasPathColumn()) return;
    const auto identity = tab->network_identity;
    const auto navigation = tab->navigation_revision;
    s.menu->SetTheme(s.darkMode, s.accentColor);
    auto columns = ui::TrackDetailsColumnMenu(*s.menu, point, tab->details_columns, vm.ShowStatusColumn());
    if (!columns) return;
    // The menu pumps messages. Its original tab may have navigated or closed.
    tab = ColumnTab(s, pane_index);
    if (!tab || tab->network_identity != identity || tab->navigation_revision != navigation) return;
    Widths(*tab).ApplyLayout(std::move(*columns));
    RememberFolderColumns(s, *tab);
    PostMessageW(s.hwnd, WM_GIT_STATUS_CHANGED, 0, 0);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}
}
