// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "ui_renderer_internal.h"

namespace pulse::ui {

void MainRenderer::TickDetailsPanelAnimation(uint64_t now, float window_width, bool animate) {
    const bool wide = terminal_visible_ ? TerminalFits(window_width)
        : window_width / scale_ >= kDetailsVisibleWindowDip;
    const bool open = (details_visible_ || terminal_visible_) && wide;
    // Resize/DPI changes follow layout immediately; toggling preserves the
    // sampled position so a quick reopen reverses without jumping.
    const bool same_width = details_motion_window_width_ == 0 || details_motion_window_width_ == window_width;
    if (!open && details_open_motion_.target > 0) preview_handler_.Hide();
    const bool next_terminal = terminal_visible_ || (!details_visible_ && terminal_mode_motion_.target > 0);
    const bool slide = animate && same_width;
    terminal_mode_motion_.Tick(next_terminal, now, slide && open && details_open_motion_.value > 0, 220);
    const bool fits_during_exit = next_terminal ? TerminalFits(window_width)
        : window_width / scale_ >= kDetailsVisibleWindowDip;
    details_open_motion_.Tick(open, now, slide && fits_during_exit, 220);
    details_motion_window_width_ = window_width;
    if (!details_open_motion_.Pending() && !open) details_exit_commands_.reset();
}

void MainRenderer::TickDetailsSections(const WindowViewModel& vm, uint64_t now,
                                       float window_width, bool animate) {
    const auto& details = vm.details;
    if (vm.settings_open || vm.terminal || !vm.details_visible || !details.has_selection ||
        details.multi_count > 1 || (details.preview_enabled && details.preview_only) ||
        DetailsPanelTargetWidth(window_width) <= 0.0f) {
        details_section_motion_ = {};
        return;
    }
    for (const auto& def : kDetailsSections) {
        const bool expanded = ((details.collapsed_mask >> def.id) & 1u) == 0;
        details_section_motion_[def.id].Tick(expanded, now, animate, BinaryTransition::kDisclosureMs);
    }
}

float MainRenderer::SidePanelContentOpacity() const {
    return 1.0f - 0.35f * std::abs(terminal_mode_motion_.target - terminal_mode_motion_.value);
}

void MainRenderer::DrawSidePanelCard(const WindowViewModel& vm, const D2D1_RECT_F& panel,
                                     const Theme& theme) {
    auto* dc = compositor_->Dc();
    const float s = scale_;
    const float radius = theme.radius_control * s;
    const auto fill = UsesNativeMica(vm) ? NativeMicaPaneFill(vm) : vm.dark && !IsHighContrast()
        ? WithAlpha(HexColor(0xFFFFFF), vm.background_image.empty() ? 0.045f : 0.09f)
        : WithAlpha(theme.surface_card, card_alpha_);
    MakeBrush(dc, fill, brFillHover_);
    FillRoundedRect(dc, brFillHover_.get(), panel.left, panel.top,
        panel.right - panel.left, panel.bottom - panel.top, radius);
    MakeBrush(dc, theme.stroke_card, brStrokeCard_);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(panel.left + s * 0.5f, panel.top + s * 0.5f,
        panel.right - s * 0.5f, panel.bottom - s * 0.5f), radius, radius), brStrokeCard_.get(), s);

    fluent::SplitterSpec splitter;
    splitter.bounds = D2D1::RectF(panel.left - 4 * s, panel.top, panel.left + 4 * s, panel.bottom);
    splitter.vertical = true;
    splitter.state.hovered = IsHovered(vm, HitTestResult::DetailsResize);
    splitter.state.pressed = vm.details_resize_pressed;
    splitter.state.hover_progress = HoverOpacity(L"side-panel:splitter", splitter.state.hovered);
    painter_.DrawSplitter(splitter);
}

void MainRenderer::DrawAnimatedDetailsPanel(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                                           const Theme& theme) {
    auto* dc = compositor_->Dc();
    const auto panel = DetailsPanelRect(rect.right, rect.bottom);
    const auto clip = D2D1::RectF(panel.left, panel.top, std::min(panel.right, rect.right - margin_), panel.bottom);
    if (clip.right <= clip.left || clip.bottom <= clip.top) return;
    const auto draw_panel = [&] {
        DrawSidePanelCard(vm, panel, theme);
        // Only the active panel paints content. Keep the common card at full
        // opacity during a mode swap so text stays legible while the width moves.
        const float opacity = SidePanelContentOpacity();
        if (opacity < 1.0f) dc->PushLayer(D2D1::LayerParameters1(clip, nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity), nullptr);
        if (vm.terminal) DrawTerminalPanel(vm, rect, theme);
        else if (vm.details_visible) DrawDetailsPanel(vm, rect, theme);
        if (opacity < 1.0f) dc->PopLayer();
    };
    const bool active = vm.terminal || vm.details_visible;
    if (active) {
        details_exit_commands_.reset();
        ComPtr<ID2D1Image> target;
        dc->GetTarget(&target);
        ComPtr<ID2D1CommandList> commands;
        if (SUCCEEDED(dc->CreateCommandList(&commands))) {
            dc->SetTarget(commands.get());
            draw_panel();
            dc->SetTarget(target.get());
            if (SUCCEEDED(commands->Close())) {
                details_exit_commands_ = std::move(commands);
                details_exit_left_ = panel.left;
            }
        }
    }
    if (!active && !details_exit_commands_.get()) return;
    dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float opacity = details_open_motion_.initialized ? details_open_motion_.value : 1;
    const auto layer = D2D1::LayerParameters1(clip, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
        D2D1::IdentityMatrix(), opacity);
    dc->PushLayer(layer, nullptr);
    if (details_exit_commands_.get())
        dc->DrawImage(details_exit_commands_.get(), D2D1::Point2F(panel.left - details_exit_left_, 0));
    else draw_panel();
    dc->PopLayer();
    dc->PopAxisAlignedClip();
}

} // namespace pulse::ui
