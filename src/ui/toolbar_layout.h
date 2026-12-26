// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <span>
#include <vector>

namespace pulse::ui {
// Stable MenuCmd IDs; this geometry header does not link the application catalog.
inline constexpr std::array<int, 10> kDefaultToolbarOrder{186, 101, 2, 3, 4, 6, 5750, 5, 7, 306};
inline constexpr std::array<int, 9> kLegacyToolbarCommands{2, 3, 4, 6, 5, 7, 306, 101, 181};
inline constexpr std::array kNavigationGlyphs{L"\xE72B", L"\xE72A", L"\xE898", L"\xE72C"};
inline constexpr float kFilterLeadingDip = 34.0f;
inline constexpr float kFilterClearInsetDip = 34.0f;
inline constexpr float kFilterMinInputDip = 40.0f;

inline auto LayoutNavigationButtons(float left, float top, float scale, float available, float back_center = 0) {
    std::array<D2D1_RECT_F, kNavigationGlyphs.size()> buttons{};
    const float step = available < 500.0f * scale ? 28.0f * scale : 34.0f * scale;
    if (back_center > 0) left = back_center - (step - 4 * scale) * 0.5f;
    for (auto& button : buttons) {
        button = {left, top, left + step - 4.0f * scale, top + 32.0f * scale};
        left += step;
    }
    return buttons;
}
struct ToolbarCommandPlacement {
    int command = 0;
    D2D1_RECT_F bounds{};
};
struct NavigationLayout {
    std::array<D2D1_RECT_F, 4> navigation{};
    D2D1_RECT_F address{}, search{}, expanded_search{}, operations{};
    bool compact_search = false;
};

inline NavigationLayout MakeNavigationLayout(float width, float scale, float top, float margin, float left,
                                             float back_center = 0) {
    NavigationLayout out;
    const float available = width - left;
    out.compact_search = available < 480 * scale;
    const float field_top = top + 4 * scale;
    const float field_bottom = top + 40 * scale;
    const float operation_width = (available < 150 * scale ? 24 : 36) * scale;
    const float gap = (available < 150 * scale ? 4 : 8) * scale;
    out.operations = {width - margin - operation_width, field_top, width - margin, field_bottom};
    const float search_width = out.compact_search ? 32 * scale :
        std::clamp(available * 0.27f, 140 * scale, 360 * scale);
    const float search_right = out.operations.left - gap;
    out.search = {search_right - search_width, field_top, search_right, field_bottom};
    out.expanded_search = out.search;
    if (out.compact_search) out.expanded_search.left = left + margin;
    out.address = {left + margin, field_top, out.search.left - gap, field_bottom};
    out.navigation = LayoutNavigationButtons(left + margin, top + 6 * scale, scale, available, back_center);
    // Leave the path editable even with two icon rails and window controls.
    for (auto& button : out.navigation) {
        const float next = button.right + 10 * scale;
        if (next + 60 * scale <= out.address.right) out.address.left = next;
        else button = {};
    }
    return out;
}

struct ToolbarLayout : NavigationLayout {
    D2D1_RECT_F create{}, extract{}, extract_all{}, archive_add{}, archive_delete{}, empty_recycle{};
    D2D1_RECT_F sort{}, group{}, filter{}, overflow{};
    std::array<D2D1_RECT_F, 9> commands{};
    std::vector<ToolbarCommandPlacement> placed_commands;
    bool has_overflow = false;
};

inline ToolbarLayout MakeToolbarLayout(float width, float scale, float top, float margin, float create_width,
                                      float left, float filter_expand = 0.0f, bool archive = false,
                                      float recycle_width = 0.0f,
                                      std::span<const int> command_order = kDefaultToolbarOrder) {
    ToolbarLayout out;
    const float available = width - left;
    static_cast<NavigationLayout&>(out) = MakeNavigationLayout(width, scale, top, margin, left);
    // Leave room for localized text ink after the icons, chevrons and insets.
    const float dropdown_width = available >= 700*scale ? 120*scale : 32*scale;
    const float filter_base = available >= 700*scale ? 88*scale : 32*scale;
    const float progress = std::clamp(filter_expand, 0.0f, 1.0f);
    // Make room for text and Clear before placing commands, even while the field is empty.
    const float filter_min = (kFilterLeadingDip + kFilterMinInputDip + kFilterClearInsetDip) * scale;
    const float reserved = filter_base + (filter_min - filter_base) * progress;
    // With two icon rails the three gaps can tighten before the buttons have to shrink.
    const float action_gap = std::clamp((available - 2*margin - 3*32*scale - reserved) / 3, 4*scale, 8*scale);
    out.overflow = {width-margin-32*scale,top+50*scale,width-margin,top+82*scale};
    const float filter_right = out.overflow.left-action_gap;
    const float dropdown_span = 2*(dropdown_width+action_gap);
    const float left_limit = filter_right-reserved-dropdown_span-action_gap;
    float x = left + margin;
    for (const int command : command_order) {
        if (command <= 0 || std::any_of(out.placed_commands.begin(), out.placed_commands.end(),
            [=](const auto& item) { return item.command == command; })) continue;
        const float command_width = command == 186 ? create_width : 30*scale;
        if (x + command_width > left_limit) { out.has_overflow = true; break; }
        const D2D1_RECT_F bounds{x, top+50*scale, x+command_width, top+82*scale};
        out.placed_commands.push_back({command, bounds});
        if (command == 186) out.create = bounds;
        for (size_t i = 0; i < kLegacyToolbarCommands.size(); ++i)
            if (command == kLegacyToolbarCommands[i]) out.commands[i] = bounds;
        x += command_width + (command == 186 ? 12*scale : 4*scale);
    }
    if (!out.placed_commands.empty()) x -= 4*scale;
    if (recycle_width > 0.0f) {
        const float right = x + action_gap + recycle_width;
        if (right <= left_limit) {
            out.empty_recycle = {x + action_gap, top + 50 * scale, right, top + 82 * scale};
            x = right;
        } else out.has_overflow = true;
    }
    const float filter_max = std::clamp(filter_right-x-dropdown_span-action_gap,
                                        filter_base,220*scale);
    const float filter_width = std::max(reserved, filter_base + (filter_max-filter_base)*progress);
    if (archive) {
        const float archive_limit = left_limit - (filter_width - reserved);
        float archive_x = x + ((!out.placed_commands.empty() || out.empty_recycle.right > out.empty_recycle.left)
            ? action_gap : 0.0f);
        const auto place_archive = [&](D2D1_RECT_F& button, float width_dip) {
            const float right = archive_x + width_dip * scale;
            if (right > archive_limit) return;
            button = {archive_x, top + 50 * scale, right, top + 82 * scale};
            archive_x = right + 4 * scale;
        };
        place_archive(out.extract, 78.0f);
        place_archive(out.extract_all, 116.0f);
        place_archive(out.archive_add, 64.0f);
        place_archive(out.archive_delete, 78.0f);
        out.has_overflow = true; // Test archive is always available in More.
    }
    out.filter = {filter_right-filter_width,top+50*scale,filter_right,top+82*scale};
    out.group = {out.filter.left-action_gap-dropdown_width,top+50*scale,
                 out.filter.left-action_gap,top+82*scale};
    out.sort = {out.group.left-action_gap-dropdown_width,top+50*scale,
                out.group.left-action_gap,top+82*scale};
    return out;
}
}
