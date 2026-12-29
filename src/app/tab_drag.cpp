// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "tab_drag.h"
#include "app_state.h"
#include "tab_transfer.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace pulse {

int TabDrag::Position() const {
    const auto it = std::find(order.begin(), order.end(), index);
    return it == order.end() ? -1 : static_cast<int>(it - order.begin());
}

void FillTabStripView(const AppState& s, ui::WindowViewModel& vm) {
    const auto& drag = s.tabDrag;
    const bool dragging = drag.active && !drag.split_target && drag.order.size() == s.window_tabs.items.size();
    const auto order = dragging ? std::span<const int>(drag.order) : std::span<const int>{};
    app::FillWindowTabStrip(vm, s.window_tabs, order);
    vm.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
    if (dragging) {
        vm.tab_drag_index = drag.run_length > 1 ? drag.run_start : drag.Position();
        vm.tab_drag_x = drag.left;
        vm.tab_drag_count = drag.run_length;
        vm.tab_drag_chip = drag.from_chip;
    }
    if (!s.tabOffsets.empty()) {
        for (size_t pos = 0; pos < vm.tabs.size(); ++pos) {
            const auto index = dragging ? static_cast<size_t>(drag.order[pos]) : pos;
            const auto off = s.tabOffsets.find(s.window_tabs.items[index].get());
            if (off != s.tabOffsets.end()) vm.tabs[pos].x_offset = off->second;
        }
    }
    for (auto& group : vm.tab_groups) {
        const auto off = s.chipOffsets.find(group.id);
        if (off != s.chipOffsets.end()) group.x_offset = off->second;
    }
}

namespace {
using Strip = ui::MainRenderer::TabStripMetrics;

Strip MeasureStrip(const AppState& s) {
    ui::WindowViewModel vm;
    FillTabStripView(s, vm);
    return s.renderer.ComputeTabStrip(vm, static_cast<float>(s.compositor.Width()));
}

void ClearSlides(AppState& s) {
    s.tabTracks.clear();
    s.tabOffsets.clear();
    s.chipTracks.clear();
    s.chipOffsets.clear();
}

float Offset(const auto& offsets, auto key) {
    const auto it = offsets.find(key);
    return it == offsets.end() ? 0.0f : it->second;
}

// Tab offsets use slot units. Chips can be narrower than a slot and slide in pixels.
void SlideTab(AppState& s, const app::LayoutTab* tab, float slots, int duration = 150) {
    s.tabTracks[tab] = {slots, duration, std::chrono::steady_clock::now()};
    s.tabOffsets[tab] = slots;
}

void SlideChip(AppState& s, int group, float pixels, int duration = 150) {
    s.chipTracks[group] = {pixels, duration, std::chrono::steady_clock::now()};
    s.chipOffsets[group] = pixels;
}

std::vector<int> TabGroups(const app::WindowTabs& tabs) {
    std::vector<int> groups;
    groups.reserve(tabs.items.size());
    for (const auto& tab : tabs.items) groups.push_back(tab->tab_group);
    return groups;
}

bool BeginDrag(AppState& s, int x) {
    auto& drag = s.tabDrag;
    const auto& items = s.window_tabs.items;
    const int count = static_cast<int>(items.size());
    const auto strip = MeasureStrip(s);
    const auto* self = strip.Tab(drag.index);
    const bool collapsed = !self && drag.from_chip;
    if (collapsed) self = strip.ChipById(drag.group_id);
    if (!self) return false;

    int first = 0, last = count - 1;
    while (first < count && !strip.Tab(first)) ++first;
    if (first == count) return false;
    while (!strip.Tab(last)) --last;
    drag.flow_left = strip.Tab(first)->left;
    drag.flow_right = strip.Tab(last)->right;
    const auto unpinned = std::find_if(items.begin(), items.end(), [](const auto& tab) { return !tab->pinned; });
    if (unpinned != items.begin() && unpinned != items.end()) {
        if (const auto* edge = strip.Tab(static_cast<int>(unpinned - items.begin()))) {
            if (!drag.from_chip && items[drag.index]->pinned) drag.flow_right = edge->left;
            else drag.flow_left = edge->left;
        }
    }

    drag.active = true;
    drag.source = items[drag.index].get();
    drag.slot_width = self->right - self->left;
    drag.pitch = strip.pitch;
    drag.press_left = self->left;
    drag.last_x = x;
    ClearSlides(s);
    drag.order.resize(items.size());
    std::iota(drag.order.begin(), drag.order.end(), 0);
    drag.run_start = drag.index;
    if (drag.from_chip) {
        const auto run = app::FindGroupRun(drag.order, TabGroups(s.window_tabs), drag.index, drag.group_id);
        if (run.len > 0) {
            drag.run_start = run.pos;
            drag.run_length = run.len;
        }
        if (collapsed) drag.chip_width = app::CollapsedChipBlockW(drag.slot_width, 4.0f * s.scale);
        else if (const auto* start = strip.Tab(drag.run_start)) drag.press_left = start->left;
    }
    return true;
}

// Keep a displaced item at its current visible position when its rest slot changes.
void DisplaceChip(AppState& s, const Strip& after, int group, float old_left, float offset) {
    if (const auto* chip = after.ChipById(group)) {
        const float pixels = app::DisplacedRestDelta(old_left, offset, chip->left);
        if (std::abs(pixels) >= 1.0f) SlideChip(s, group, pixels);
    }
}

void MoveCollapsedGroup(AppState& s, const Strip& before, int adjacent, int dir) {
    auto& drag = s.tabDrag;
    const auto* neighbor = s.window_tabs.items[drag.order[adjacent]].get();
    const auto* span = before.Tab(adjacent);
    const int chip = span ? 0 : neighbor->tab_group;
    if (chip) span = before.ChipById(chip);
    if (!span || span->right <= span->left) return;
    const float offset = chip ? Offset(s.chipOffsets, chip) : Offset(s.tabOffsets, neighbor) * drag.pitch;
    const float center = span->left + offset + (span->right - span->left) * 0.5f;
    if (!app::ChipBlockCrossed(drag.left, drag.chip_width, center, dir)) return;
    drag.run_start = app::MoveTabRun(drag.order, drag.run_start, drag.run_length, dir);
    const auto after = MeasureStrip(s);
    if (chip) {
        DisplaceChip(s, after, chip, span->left, offset);
    } else if (const auto* next = after.Tab(adjacent - dir * drag.run_length); next && drag.pitch > 0) {
        const float slots = app::DisplacedRestDelta(span->left, offset, next->left) / drag.pitch;
        if (std::abs(slots) >= 0.01f) SlideTab(s, neighbor, slots);
    }
}

// A single tab passes an adjacent group as one unit, including a collapsed chip.
void CrossGroup(AppState& s, const Strip& before, int adjacent, int group, int dir) {
    auto& drag = s.tabDrag;
    const auto run = app::FindGroupRun(drag.order, TabGroups(s.window_tabs), adjacent, group);
    if (!run.len) return;
    const auto* first = before.Tab(run.pos);
    const auto* last = before.Tab(run.pos + run.len - 1);
    const bool collapsed = !first || !last;
    if (collapsed) first = last = before.ChipById(group);
    if (!first) return;
    const auto* member = s.window_tabs.items[drag.order[run.pos]].get();
    const float offset = collapsed ? Offset(s.chipOffsets, group) : Offset(s.tabOffsets, member) * drag.pitch;
    const float center = (first->left + last->right) * 0.5f + offset;
    if (!app::ChipBlockCrossed(drag.left, drag.slot_width, center, dir)) return;

    const int start = app::MoveTabRun(drag.order, run.pos, run.len, -dir);
    const auto after = MeasureStrip(s);
    if (collapsed) {
        DisplaceChip(s, after, group, first->left, offset);
    } else if (drag.pitch > 0) {
        for (int pos = start; pos < start + run.len; ++pos) {
            const auto* tab = s.window_tabs.items[drag.order[pos]].get();
            const auto* old = before.Tab(pos + dir);
            const auto* next = after.Tab(pos);
            if (!old || !next) continue;
            const float pixels = app::DisplacedRestDelta(old->left, Offset(s.tabOffsets, tab) * drag.pitch, next->left);
            const float slots = pixels / drag.pitch;
            if (std::abs(slots) >= 0.01f) SlideTab(s, tab, slots);
        }
    }
}

// A grouped member moving past a free tab keeps its group contiguous.
void CrossFreeTab(AppState& s, const Strip& before, int pos, int group, int dir) {
    auto& drag = s.tabDrag;
    std::vector<int> previous(drag.order.size());
    for (int i = 0; i < static_cast<int>(drag.order.size()); ++i) previous[drag.order[i]] = i;
    if (!app::MoveTabGroupAcrossFreeTab(drag.order, TabGroups(s.window_tabs), pos, dir)) return;
    const auto after = MeasureStrip(s);
    for (int i = 0; i < static_cast<int>(drag.order.size()); ++i) {
        const int index = drag.order[i];
        if (index == drag.index || previous[index] == i) continue;
        const auto* old = before.Tab(previous[index]);
        const auto* next = after.Tab(i);
        if (!old || !next) continue;
        const auto* tab = s.window_tabs.items[index].get();
        const float pixels = app::DisplacedRestDelta(old->left, Offset(s.tabOffsets, tab) * drag.pitch, next->left);
        SlideTab(s, tab, pixels / drag.pitch);
    }
    const auto* old = before.ChipById(group);
    const auto* next = after.ChipById(group);
    if (old && next)
        SlideChip(s, group, app::DisplacedRestDelta(old->left, Offset(s.chipOffsets, group), next->left));
}

void Reorder(AppState& s, int dir) {
    auto& drag = s.tabDrag;
    const int pos = drag.from_chip ? drag.run_start : drag.Position();
    const int adjacent = dir < 0 ? pos - 1 : pos + drag.run_length;
    if (pos < 0 || adjacent < 0 || adjacent >= static_cast<int>(drag.order.size())) return;
    const auto before = MeasureStrip(s);
    if (drag.chip_width > 0) return MoveCollapsedGroup(s, before, adjacent, dir);

    const auto* neighbor = s.window_tabs.items[drag.order[adjacent]].get();
    const int group = s.window_tabs.items[drag.index]->tab_group;
    if (!drag.from_chip && neighbor->tab_group && neighbor->tab_group != group)
        return CrossGroup(s, before, adjacent, neighbor->tab_group, dir);

    const auto* slot = before.Tab(adjacent);
    const float left = slot ? slot->left : drag.flow_left + static_cast<float>(adjacent) * drag.pitch;
    const float offset = Offset(s.tabOffsets, neighbor);
    const float center = left + offset * drag.pitch + drag.slot_width * 0.5f;
    if (!app::ChipBlockCrossed(drag.left, drag.run_length * drag.slot_width, center, dir)) return;
    if (!drag.from_chip && group && !neighbor->tab_group) {
        CrossFreeTab(s, before, pos, group, dir);
    } else if (drag.from_chip) {
        drag.run_start = app::MoveTabRun(drag.order, pos, drag.run_length, dir);
        const float start = static_cast<float>(-dir * drag.run_length) + offset;
        if (std::abs(start) >= 0.01f) SlideTab(s, neighbor, start);
    } else {
        std::swap(drag.order[pos], drag.order[adjacent]);
        const float start = static_cast<float>(adjacent) + offset - static_cast<float>(pos);
        if (std::abs(start) >= 0.01f) SlideTab(s, neighbor, start);
    }
}

// Pull toward the file pane to switch from reordering to splitting. Resolve
// against the original strip so passing other tabs cannot change the target.
bool UpdateSplitTarget(AppState& s, int x, int y) {
    auto& drag = s.tabDrag;
    drag.split_target = nullptr;
    drag.split_index = -1;
    const bool vertical = s.renderer.VerticalTabs();
    const int inward = vertical ? x - drag.press.x : y - drag.press.y;
    if (drag.from_chip || inward < 9.0f * s.scale || s.window_tabs.items[drag.index]->pinned) return false;
    ui::WindowViewModel vm;
    app::FillWindowTabStrip(vm, s.window_tabs);
    vm.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
    vm.vertical_tabs = vertical;
    const auto strip = s.renderer.ComputeTabStrip(vm, static_cast<float>(s.compositor.Width()));
    const float depth = (vertical ? x : y) - (strip.y + strip.h);
    const float along = static_cast<float>(vertical ? y : x);
    if (depth < -std::min(14.0f * s.scale, strip.h * 0.35f) || depth >= 54.0f * s.scale ||
        along < (vertical ? strip.viewport.top : strip.viewport.left) ||
        along >= (vertical ? strip.viewport.bottom : strip.viewport.right)) return false;
    for (int i = 0; i < static_cast<int>(vm.tabs.size()); ++i) {
        const auto* slot = strip.Tab(i);
        if (!slot || along < slot->left || along >= slot->right) continue;
        if (!CanSplitLayoutTabs(s, drag.index, i)) return false;
        drag.split_target = s.window_tabs.items[i].get();
        drag.split_index = i;
        drag.stacked = depth >= 20.0f * s.scale;
        drag.split_point = {x, y};
        return true;
    }
    return false;
}

void SettleDrag(AppState& s, int pos) {
    const auto& drag = s.tabDrag;
    if (drag.pitch <= 0) return;
    const auto strip = MeasureStrip(s);
    const bool chip = drag.chip_width > 0;
    const auto* slot = chip ? strip.ChipById(drag.group_id) : strip.Tab(pos);
    const float target = slot ? slot->left : drag.flow_left + static_cast<float>(pos) * drag.pitch;
    const float delta = drag.left - target;
    const float width = chip ? drag.pitch : drag.slot_width;
    const int duration = static_cast<int>(std::abs(delta) * 250.0f / std::max(1.0f, width));
    if (duration < 50) return;
    if (chip) SlideChip(s, drag.group_id, delta, duration);
    else SlideTab(s, s.window_tabs.items[drag.index].get(), delta / drag.pitch, duration);
}
} // namespace

bool UpdateTabDrag(AppState& s, int x, int y) {
    auto& drag = s.tabDrag;
    const int axis = s.renderer.VerticalTabs() ? y : x;
    const int origin = s.renderer.VerticalTabs() ? drag.press.y : drag.press.x;
    const auto count = s.window_tabs.items.size();
    if (!s.pane || drag.index < 0 || static_cast<size_t>(drag.index) >= count ||
        (drag.source && s.window_tabs.items[drag.index].get() != drag.source) ||
        (drag.active && drag.order.size() != count)) {
        CancelTabDrag(s);
        return false;
    }
    if (!drag.active) {
        if (std::abs(x - drag.press.x) < 2 && std::abs(y - drag.press.y) < GetSystemMetrics(SM_CYDRAG))
            return false;
        if (!BeginDrag(s, s.renderer.VerticalTabs() ? origin : axis)) {
            drag.pending = false;
            return false;
        }
    }
    const bool was_split = drag.split_target != nullptr;
    if (UpdateSplitTarget(s, x, y)) {
        if (!was_split) ClearSlides(s);
        return true;
    }
    const float width = drag.chip_width > 0 ? drag.chip_width : drag.slot_width * drag.run_length;
    drag.left = std::clamp(drag.press_left + static_cast<float>(axis - origin),
        drag.flow_left, std::max(drag.flow_left, drag.flow_right - width));
    const int dx = axis - drag.last_x;
    if (std::abs(dx) >= 2) {
        drag.last_x = axis;
        Reorder(s, dx < 0 ? -1 : 1);
    }
    return true;
}

void CommitTabDrag(AppState& s) {
    const auto& drag = s.tabDrag;
    auto& tabs = s.window_tabs;
    if (drag.split_target) {
        const auto source = static_cast<size_t>(drag.index);
        const auto target = static_cast<size_t>(drag.split_index);
        const bool valid = source < tabs.items.size() && target < tabs.items.size() &&
            tabs.items[source].get() == drag.source && tabs.items[target].get() == drag.split_target;
        const bool stacked = drag.stacked;
        CancelTabDrag(s);
        if (valid) SplitLayoutTabs(s, source, target, stacked);
        return;
    }
    const int pos = drag.Position();
    if (!s.pane || pos < 0 || drag.order.size() != tabs.items.size()) return;
    SettleDrag(s, pos);

    // The order starts as an identity permutation and changes only by swaps or rotations.
    if (!std::is_sorted(drag.order.begin(), drag.order.end())) {
        std::vector<std::unique_ptr<app::LayoutTab>> reordered;
        reordered.reserve(tabs.items.size());
        const size_t active = tabs.active;
        for (int index : drag.order) {
            if (static_cast<size_t>(index) == active) tabs.active = reordered.size();
            reordered.push_back(std::move(tabs.items[index]));
        }
        tabs.items = std::move(reordered);
    }
    if (drag.from_chip) return;

    auto& moved = *tabs.items[pos];
    const int prev = pos > 0 ? tabs.items[pos - 1]->tab_group : 0;
    const int next = pos + 1 < static_cast<int>(tabs.items.size()) ? tabs.items[pos + 1]->tab_group : 0;
    if (prev && prev == next) moved.tab_group = prev;
    else if (!moved.tab_group && (!prev || !next)) moved.tab_group = prev ? prev : next;
    if (moved.tab_group) app::NormalizeGroupRuns(tabs);
    std::erase_if(tabs.tab_groups, [&](const auto& group) {
        return std::none_of(tabs.items.begin(), tabs.items.end(),
            [&](const auto& tab) { return tab->tab_group == group.id; });
    });
}

void CancelTabDrag(AppState& s) {
    s.tabDrag = {};
    ClearSlides(s);
}

} // namespace pulse
