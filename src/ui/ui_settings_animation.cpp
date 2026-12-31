// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "ui_renderer.h"
#include "ui_renderer_internal.h"

namespace pulse::ui {

float MainRenderer::MaintenanceProgress(const WindowViewModel& vm) const {
    if (vm.settings_page != 1) return -1.0f;
    const auto it = hover_tracks_.find(L"settings-maintenance");
    if (it == hover_tracks_.end()) return -1.0f;
    return it->second.animation.value;
}

float MainRenderer::DisclosureProgress(const std::wstring& key, bool expanded) {
    auto& track = hover_tracks_[key];
    track.frame = settings_switch_frame_;
    track.animation.Tick(expanded, settings_switch_now_, motion_enabled_ && !IsHighContrast(),
                         BinaryTransition::kDisclosureMs);
    surface_animating_ |= track.animation.Pending();
    return track.animation.value;
}

void MainRenderer::PruneHoverTracks() {
    std::erase_if(hover_tracks_, [&](const auto& item) { return item.second.frame != settings_switch_frame_; });
    std::erase_if(control_hover_tracks_, [&](const ControlHoverTrack& item) {
        const auto& animation = item.state.animation;
        return item.state.frame != settings_switch_frame_ || (!animation.Pending() && animation.value == 0);
    });
}

float MainRenderer::TickHover(HoverTrack& track, bool hovered, float enter_ms, float exit_ms) {
    track.frame = settings_switch_frame_;
    track.animation.TickHover(hovered, settings_switch_now_, motion_enabled_ && !IsHighContrast(),
                              enter_ms, exit_ms);
    surface_animating_ |= track.animation.Pending();
    return track.animation.value;
}

float MainRenderer::HoverOpacity(const std::wstring& key, bool hovered, float enter_ms, float exit_ms) {
    return TickHover(hover_tracks_[key], hovered, enter_ms, exit_ms);
}

float MainRenderer::ControlHoverOpacity(const D2D1_RECT_F& bounds, bool hovered) {
    // Usually only the pointer target and its predecessor need a track.
    // Avoid formatting four coordinates for every idle control every frame.
    const auto it = std::find_if(control_hover_tracks_.begin(), control_hover_tracks_.end(),
        [&](const ControlHoverTrack& item) { return item.Matches(painting_pane_, bounds); });
    if (!hovered && it == control_hover_tracks_.end()) return 0;
    auto& track = it != control_hover_tracks_.end() ? it->state :
        control_hover_tracks_.emplace_back(ControlHoverTrack{painting_pane_, bounds, {}}).state;
    return TickHover(track, hovered, BinaryTransition::kHoverEnterMs, BinaryTransition::kHoverExitMs);
}

void MainRenderer::DrawSettingsSwitch(const WindowViewModel& vm, const std::wstring& key, const D2D1_RECT_F& bounds,
                                      fluent::ControlState state) {
    state.pressed = state.enabled && SettingsPressed(vm, bounds);
    auto& track = settings_switch_tracks_[key];
    track.frame = settings_switch_frame_;
    track.transition.Tick(state.checked, settings_switch_now_, motion_enabled_ && !IsHighContrast(), 160.0f);
    state.check_progress = track.transition.value;
    settings_switch_animating_ |= track.transition.Pending();
    painter_.DrawSwitch(bounds, L"", state);
}

} // namespace pulse::ui
