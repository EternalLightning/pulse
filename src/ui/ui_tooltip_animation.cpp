// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "ui_renderer.h"
#include "ui_renderer_internal.h"
#include "tooltip_layout.h"

namespace pulse::ui {

TooltipTarget TooltipTarget::FromWindow(const WindowViewModel& vm) {
    const bool suppressed = vm.change_popover.visible || !vm.drag_badge.empty() ||
        vm.tab_drag_index >= 0 || vm.tag_drag_group >= 0 || vm.sidebar_group_drag_id >= 0 ||
        vm.sidebar_pin_drag_index >= 0 || vm.address_search_scope_open || vm.address_search_options_open;
    return {vm.tooltip_text, {vm.tooltip_x, vm.tooltip_y}, vm.hover_region,
        vm.hover_control_index, vm.hover_sub_index, suppressed};
}

void MainRenderer::ResetTooltip() {
    tooltip_transition_ = {};
    tooltip_text_.clear();
    tooltip_layout_.reset();
}

void MainRenderer::UpdateTooltipAnimation(const TooltipTarget& target, uint64_t now, bool animate) {
    if (target.suppressed) {
        ResetTooltip();
        return;
    }
    const bool visible = !target.text.empty();
    const bool changed = visible && (tooltip_text_ != target.text ||
        tooltip_hover_region_ != target.region || tooltip_control_index_ != target.index ||
        tooltip_sub_index_ != target.sub_index);
    if (changed) {
        // Replace one retained label atomically; old and new text never overlap.
        tooltip_transition_ = {};
        tooltip_layout_.reset();
        tooltip_text_ = target.text;
        tooltip_hover_region_ = target.region;
        tooltip_control_index_ = target.index;
        tooltip_sub_index_ = target.sub_index;
    }
    if (visible) {
        tooltip_x_ = target.point.x;
        tooltip_y_ = target.point.y;
    }
    tooltip_transition_.TickHover(visible, now, animate, 100.0f, 120.0f);
    if (!visible && !tooltip_transition_.Pending()) ResetTooltip();
    surface_animating_ |= tooltip_transition_.Pending();
}

void MainRenderer::DrawTooltip(const TooltipTarget& target, const D2D1_RECT_F& rect,
                               const Theme& theme, uint64_t now, bool animate) {
    if (target.text.empty() && tooltip_text_.empty()) return;
    const bool moved = !target.text.empty() && (tooltip_x_ != target.point.x || tooltip_y_ != target.point.y);
    UpdateTooltipAnimation(target, now, animate && motion_enabled_ && !IsHighContrast());
    const float opacity = tooltip_transition_.value;
    if (tooltip_text_.empty() || opacity <= 0.0f) return;
    auto* dc = compositor_->Dc();
    const bool above_status = tooltip_hover_region_ == HitTestResult::StatusBarCancelSearch;
    // Moving inside the same row preserves the measured line breaks.
    if (!tooltip_layout_.get() || tooltip_area_.left != rect.left || tooltip_area_.top != rect.top ||
        tooltip_area_.right != rect.right || tooltip_area_.bottom != rect.bottom) {
        tooltip_layout_.reset();
        tooltip_area_ = rect;
        tooltip_bounds_ = MakeTooltipLayout(compositor_->DwriteFactory(), compositor_->SmallFormat(),
            tooltip_text_, scale_, rect, tooltip_x_, tooltip_y_, status_height_, above_status, &tooltip_layout_);
    } else if (moved) {
        tooltip_bounds_ = PlaceTooltip(rect, scale_, tooltip_x_, tooltip_y_, status_height_, above_status,
            tooltip_bounds_.right - tooltip_bounds_.left, tooltip_bounds_.bottom - tooltip_bounds_.top);
    }
    if (!tooltip_layout_.get()) return;
    const auto& bounds = tooltip_bounds_;
    const float bx = bounds.left, by = bounds.top;
    const float bw = bounds.right - bx, bh = bounds.bottom - by;
    const bool layered = opacity < 1.0f;
    if (layered) {
        const auto layer = D2D1::LayerParameters1(rect, nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity);
        dc->PushLayer(layer, nullptr);
    }
    MakeBrush(dc, theme.surface_flyout, brFillHover_);
    FillRoundedRect(dc, brFillHover_.get(), bx, by, bw, bh, 4.0f * scale_);
    MakeBrush(dc, theme.stroke_card, brStrokeCard_);
    dc->DrawRoundedRectangle(D2D1::RoundedRect(bounds, 4.0f * scale_, 4.0f * scale_),
        brStrokeCard_.get(), 1.0f);
    MakeBrush(dc, theme.text, brText_);
    const auto origin = D2D1::Point2F(bx + 10.0f * scale_, by + 6.0f * scale_);
    if (IsHighContrast()) dc->DrawTextLayout(origin, tooltip_layout_.get(), brText_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    else compositor_->DrawTextLayout(origin, tooltip_layout_.get(), brText_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (layered) dc->PopLayer();
}

} // namespace pulse::ui
