// SPDX-License-Identifier: Apache-2.0
#include "ui_renderer.h"
#include "terminal_surface.h"
#include "ui_renderer_internal.h"
#include "../common/localization.h"

namespace pulse::ui {

D2D1_RECT_F MainRenderer::TerminalBodyRect(float w, float h) const {
    const auto panel = DetailsPanelRect(w, h);
    if (panel.right <= panel.left) return {};
    return D2D1::RectF(panel.left + 12 * scale_, panel.top + 48 * scale_,
                      panel.right - 12 * scale_, panel.bottom - 10 * scale_);
}

D2D1_RECT_F MainRenderer::TerminalCloseRect(float w, float h) const {
    const auto panel = DetailsPanelRect(w, h);
    if (panel.right <= panel.left) return {};
    return D2D1::RectF(panel.right - 39 * scale_, panel.top + 6 * scale_,
                      panel.right - 7 * scale_, panel.top + 38 * scale_);
}

void MainRenderer::DrawTerminalPanel(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                                     const Theme& theme) {
    const auto body = TerminalBodyRect(rect.right, rect.bottom);
    const float s = scale_;

    const auto close_bounds = TerminalCloseRect(rect.right, rect.bottom);
    const auto panel = DetailsPanelRect(rect.right, rect.bottom);
    auto* dc = compositor_->Dc();
    const auto title = l10n::Get(l10n::StringId::TerminalPanel);
    MakeBrush(dc, theme.text, brText_);
    DrawTextRect(dc, compositor_->HeaderFormat(), brText_.get(), title, body.left, panel.top,
        close_bounds.left - body.left - 8 * s, 44 * s);
    fluent::ButtonSpec close;
    close.bounds = close_bounds;
    close.glyph = L"\xE711";
    close.icon_only = true;
    close.kind = fluent::ButtonKind::Transparent;
    close.bordered = false;
    close.state.hovered = IsHovered(vm, HitTestResult::TerminalClose);
    close.state.pressed = close.state.hovered && vm.terminal_close_pressed;
    close.state.hover_progress = HoverOpacity(L"terminal:close", close.state.hovered);
    painter_.DrawButton(close);

    vm.terminal->Draw(*compositor_, theme, body, s, vm.terminal_focused,
        !details_open_motion_.Pending() && !terminal_mode_motion_.Pending(),
        MotionEnabled() && !IsHighContrast());
}

} // namespace pulse::ui
