// SPDX-License-Identifier: Apache-2.0
#include "file_picker_tree.h"

#include "animation_clock.h"
#include "ui_compositor.h"
#include "ui_renderer.h"
#include "../common/localization.h"
#include "../common/path_utils.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pulse::ui {
namespace {

constexpr float kRowDip = 30.0f;
constexpr float kGroupGapDip = 12.0f;
constexpr float kDisclosureDip = 20.0f;
constexpr float kScrollbarDip = 10.0f;
constexpr wchar_t kDriveGlyph[] = L"\xE7F1";
constexpr wchar_t kFolderGlyph[] = L"\xE8B7";

bool Contains(D2D1_RECT_F rect, float x, float y) {
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

bool IsWithin(std::wstring_view path, std::wstring_view root) {
    return !root.empty() && path.size() >= root.size() &&
        (path.size() == root.size() || root.back() == L'\\' || path[root.size()] == L'\\') &&
        CompareStringOrdinal(path.data(), static_cast<int>(root.size()),
            root.data(), static_cast<int>(root.size()), TRUE) == CSTR_EQUAL;
}

} // namespace

FilePickerTree::~FilePickerTree() {
    for (const auto* node : pending_) node->listing->cancelled.store(true, std::memory_order_relaxed);
    if (places_request_) places_request_->cancelled.store(true, std::memory_order_relaxed);
}

FilePickerTree::Node& FilePickerTree::AddRoot(Group group, PickerPlace place) {
    auto node = std::make_unique<Node>();
    const bool drive = path::IsDriveRootPath(place.directory);
    node->label = std::move(place.label);
    node->glyph = drive ? kDriveGlyph : std::move(place.glyph);
    node->icon_color = place.icon_color;
    node->use_path_icon = !drive && (place.use_path_icon || node->glyph == kFolderGlyph);
    node->target.directory = std::move(place.directory);
    node->target.native_folder = place.native_folder;
    return *roots_[group].emplace_back(std::move(node));
}

void FilePickerTree::ApplyPlaces(PickerPlaces places) {
    catalog_ = std::move(places.catalog);
    for (auto& place : places.onedrive) AddRoot(OneDrive, std::move(place));
    for (auto& place : places.open_tabs) AddRoot(OpenTabs, std::move(place)).shortcut = true;
    for (auto& place : places.quick_access) AddRoot(QuickAccess, std::move(place)).pinned = true;
    if (pulse_folder_) {
        AddRoot(QuickAccess, {l10n::Get(l10n::StringId::PickerPulseFolder), {}, kFolderGlyph}).target.pulse_folder = true;
    }
    for (auto& place : places.network) AddRoot(Devices, std::move(place));
    for (auto& place : places.portable_devices) AddRoot(Devices, std::move(place));
}

void FilePickerTree::Initialize(HWND window, model::FileVisibility visibility, bool pulse_folder,
                                const PickerPlacesLoader& load_places) {
    window_ = window;
    visibility_ = visibility;
    pulse_folder_ = pulse_folder;
    computer_ = &AddRoot(Devices, {l10n::Get(l10n::StringId::ThisPc), {}, L"\xE977"});
    computer_->expanded = true;
    Fetch(*computer_);
    if (load_places) {
        auto request = std::make_shared<ListingRequest>();
        request->window = window_;
        request->load_places = load_places;
        if (SubmitPickerListing(request)) places_request_ = std::move(request);
    }
    if (!places_request_) ApplyPlaces({});
    RebuildRows(false);
}

void FilePickerTree::Layout(D2D1_RECT_F bounds, float scale, bool animate) {
    if (scale_ != scale) {
        offset_ *= scale / scale_;
        scroll_.Reset();
    }
    scale_ = scale;
    bounds_ = bounds;
    Tick(AnimationTimeMs(), animate);
}

void FilePickerTree::MarkInitialDirectory(std::wstring_view directory, bool animate) {
    if (selected_) return;
    directory_ = directory;
    mark_initial_directory_ = true;
    SyncPath(animate);
}

FilePickerTree::Target FilePickerTree::Activate(Node& node) {
    selected_ = cursor_ = &node;
    mark_initial_directory_ = resolving_initial_directory_ = false;
    return node.target;
}

void FilePickerTree::Fetch(Node& node) {
    if (node.loaded || node.listing || node.failed || !node.Expandable()) return;
    auto request = std::make_shared<ListingRequest>();
    request->window = window_;
    request->directory = node.target.directory;
    request->mode = PickerMode::Folder;
    request->visibility = visibility_;
    node.failed = !SubmitPickerListing(request);
    if (node.failed) return;
    node.listing = std::move(request);
    pending_.push_back(&node);
}

bool FilePickerTree::ApplyListing(UINT_PTR token, bool animate) {
    const auto now = AnimationTimeMs();
    const bool places_ready = places_request_ && (!token || places_request_->token == token) &&
        places_request_->ready.load(std::memory_order_acquire);
    if (places_ready) {
        ApplyPlaces(std::move(places_request_->places));
        places_request_.reset();
    }
    bool changed = false;
    std::erase_if(pending_, [&](Node* node) {
        if ((token && node->listing->token != token) ||
            !node->listing->ready.load(std::memory_order_acquire)) return false;
        auto request = std::move(node->listing);
        changed = true;
        node->loaded = request->succeeded;
        node->failed = !node->loaded;
        if (node->loaded) {
            node->target.directory = std::move(request->directory);
            const auto& directory = node->target.directory;
            const auto prefix = directory.empty() || directory.back() == L'\\' ? directory : directory + L'\\';
            for (const int index : request->projection.indices) {
                auto child = std::make_unique<Node>();
                child->label = (*request->base)[static_cast<size_t>(index)].name;
                child->target.directory = prefix + child->label;
                child->parent = node;
                child->glyph = node == computer_ ? kDriveGlyph : kFolderGlyph;
                child->use_path_icon = node != computer_;
                node->children.push_back(std::move(child));
            }
        }
        if (std::exchange(node->reveal_on_load, false) && animate && node->expanded && !node->children.empty())
            StartBranchMotion(*node, now);
        return true;
    });
    if (changed || places_ready) {
        if (resolving_initial_directory_ || (places_ready && mark_initial_directory_)) SyncPath(animate);
        else RebuildRows(animate);
    }
    return changed || places_ready;
}

void FilePickerTree::SyncPath(bool animate) {
    if (!computer_) return;
    auto* node = computer_;
    for (const auto& group : roots_) for (const auto& root : group) {
        const auto& target = root->target.directory;
        if (target.size() > node->target.directory.size() &&
            ((!root->pinned && !root->shortcut) || target.size() == directory_.size()) &&
            IsWithin(directory_, target)) node = root.get();
    }
    while (node && node->target.directory.size() != directory_.size()) {
        node->expanded = true;
        Fetch(*node);
        if (node->listing) break;
        const auto child = std::find_if(node->children.begin(), node->children.end(),
            [&](const auto& item) { return IsWithin(directory_, item->target.directory); });
        if (child == node->children.end()) { node = nullptr; break; }
        node = child->get();
    }
    selected_ = node && node->target.directory.size() == directory_.size() ? node : nullptr;
    resolving_initial_directory_ = !selected_ && node && node->listing;
    RebuildRows(animate);
}

void FilePickerTree::AppendRows(Node& node) {
    rows_.push_back(&node);
    if (node.expanded) for (const auto& child : node.children) AppendRows(*child);
}

void FilePickerTree::RebuildRows(bool animate) {
    rows_.clear();
    for (const auto& group : roots_) {
        if (group.empty()) continue;
        group.front()->divider = !rows_.empty();
        for (const auto& root : group) AppendRows(*root);
    }
    while (cursor_ && std::find(rows_.begin(), rows_.end(), cursor_) == rows_.end()) cursor_ = cursor_->parent;
    if (reveal_after_motion_) reveal_after_motion_ = cursor_;
    last_draw_offset_ = -1.0f;
    const auto now = AnimationTimeMs();
    LayoutRows(now, animate);
    scroll_.Tick(offset_, Maximum(), now, animate);
}

float FilePickerTree::AppendPaintedRows(Node& node, float top, bool interactive) {
    const float children_top = top + kRowDip;
    painted_rows_.push_back({&node, top, children_top, interactive});
    const float expansion = node.branch.initialized ? node.branch.value : (node.expanded ? 1.0f : 0.0f);
    if (expansion == 0.0f || node.children.empty()) return children_top;

    const auto first_child = painted_rows_.size();
    float bottom = children_top;
    for (const auto& child : node.children)
        bottom = AppendPaintedRows(*child, bottom, interactive && node.expanded);
    if (expansion == 1.0f) return bottom;

    // Reveal a single clipped strip of descendants while the following rows move with its edge.
    bottom = std::lerp(children_top, bottom, expansion);
    const auto cut = std::lower_bound(painted_rows_.begin() + first_child, painted_rows_.end(), bottom,
        [](const Row& row, float edge) { return row.top < edge; });
    painted_rows_.resize(static_cast<size_t>(cut - painted_rows_.begin()));
    if (painted_rows_.size() > first_child) painted_rows_.back().bottom = std::min(painted_rows_.back().bottom, bottom);
    return bottom;
}

void FilePickerTree::LayoutRows(uint64_t now, bool animate) {
    std::erase_if(moving_branches_, [&](Node* node) {
        node->branch.Tick(node->expanded, now, animate, BinaryTransition::kDisclosureMs);
        if (node->branch.Pending()) return false;
        node->branch = {};
        return true;
    });
    painted_rows_.clear();
    content_height_ = 0.0f;
    for (const auto& group : roots_) {
        if (group.empty()) continue;
        if (group.front()->divider) content_height_ += kGroupGapDip;
        for (const auto& root : group) content_height_ = AppendPaintedRows(*root, content_height_, true);
    }
    if (moving_branches_.empty() && reveal_after_motion_)
        ScrollToRow(std::exchange(reveal_after_motion_, nullptr), now, animate);
}

void FilePickerTree::StartBranchMotion(Node& node, uint64_t now) {
    if (node.branch.initialized) return;
    node.branch.Tick(!node.expanded, now, false, BinaryTransition::kDisclosureMs);
    moving_branches_.push_back(&node);
}

void FilePickerTree::Toggle(Node& node, bool animate) {
    if (!node.Expandable()) return;
    node.expanded = !node.expanded;
    node.reveal_on_load = node.expanded && animate && !node.loaded;
    if (node.expanded) {
        node.failed = false;
        Fetch(node);
    } else resolving_initial_directory_ = false;
    if (animate && !node.children.empty()) StartBranchMotion(node, AnimationTimeMs());
    RebuildRows(animate);
    Reveal(cursor_, animate);
}

float FilePickerTree::Viewport() const { return std::max(0.0f, bounds_.bottom - bounds_.top); }

float FilePickerTree::Maximum() const {
    return std::max(0.0f, content_height_ * scale_ - Viewport());
}

size_t FilePickerTree::FirstRowEndingAfter(float y) const {
    const float dip = (y - bounds_.top + offset_) / scale_;
    const auto found = std::upper_bound(painted_rows_.begin(), painted_rows_.end(), dip,
        [](float height, const Row& row) { return height < row.bottom; });
    return static_cast<size_t>(found - painted_rows_.begin());
}

D2D1_RECT_F FilePickerTree::RowBounds(const Row& row) const {
    return D2D1::RectF(bounds_.left, bounds_.top + row.top * scale_ - offset_,
        bounds_.right - kScrollbarDip * scale_, bounds_.top + (row.top + kRowDip) * scale_ - offset_);
}

D2D1_RECT_F FilePickerTree::DisclosureBounds(const Row& row) const {
    auto bounds = RowBounds(row);
    int depth = 0;
    for (auto* parent = row.node->parent; parent; parent = parent->parent) ++depth;
    const float indent = std::max(0.0f, std::min(14.0f * static_cast<float>(depth) * scale_,
        bounds.right - bounds.left - 100.0f * scale_));
    bounds.left += indent;
    bounds.right = bounds.left + kDisclosureDip * scale_;
    return bounds;
}

fluent::ScrollbarSpec FilePickerTree::Scrollbar() const {
    return {bounds_, offset_, Viewport(), content_height_ * scale_,
        scrollbar_hover_.value, 1.0f, true};
}

bool FilePickerTree::Draw(Compositor& compositor, MainRenderer& renderer, fluent::Painter& painter, const Theme& theme,
                          bool enabled, bool focused, bool high_contrast,
                          std::optional<D2D1_POINT_2F> pointer, uint64_t now, bool animate) {
    const auto* hovered = enabled && pointer && !dragging_ ? Hit(pointer->x, pointer->y) : nullptr;
    scrollbar_hover_.TickHover(Maximum() > 0 && enabled &&
        (dragging_ || (pointer && OnScrollbar(pointer->x, pointer->y))), now, animate);
    bool pending = scrollbar_hover_.Pending();
    const bool steady = last_draw_offset_ == offset_;
    last_draw_offset_ = offset_;
    const auto previous_frame = draw_frame_++;
    auto* dc = compositor.Dc();
    dc->PushAxisAlignedClip(bounds_, D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = FirstRowEndingAfter(bounds_.top); i < painted_rows_.size(); ++i) {
        const auto& row = painted_rows_[i];
        auto rect = RowBounds(row);
        auto& node = *row.node;
        if (node.divider) {
            const float y = std::round(rect.top - kGroupGapDip * scale_ * 0.5f);
            painter.FillRoundedRect(D2D1::RectF(rect.left + 9.0f * scale_, y,
                rect.right - 5.0f * scale_, y + std::max(1.0f, scale_)), 0.0f, theme.stroke_divider);
        }
        if (rect.top >= bounds_.bottom) break;
        const auto disclosure = DisclosureBounds(row);
        const bool clipped = row.bottom < row.top + kRowDip;
        if (clipped) dc->PushAxisAlignedClip(D2D1::RectF(rect.left, rect.top, rect.right,
            bounds_.top + row.bottom * scale_ - offset_), D2D1_ANTIALIAS_MODE_ALIASED);
        rect.left = disclosure.right - 3.0f * scale_;
        fluent::SidebarItemSpec item{};
        item.bounds = rect;
        item.text = node.label;
        item.glyph = node.expanded && node.glyph == kFolderGlyph ? std::wstring_view{L"\xE838"} : node.glyph;
        item.icon_color = node.use_path_icon && node.icon_color.a <= 0.0f ? theme.icon_folder : node.icon_color;
        item.trailing_reserve = node.pinned ? 20.0f * scale_ : 0.0f;
        item.show_selection_indicator = true;
        item.state.enabled = enabled;
        item.state.selected = &node == selected_;
        item.state.hovered = &node == hovered;
        item.state.pressed = &node == pressed_ && !pressed_disclosure_;
        item.state.keyboard_focus = focused && &node == cursor_;
        const bool was_visible = previous_frame != 0 && node.draw_frame == previous_frame;
        node.draw_frame = draw_frame_;
        node.hover.TickHover(item.state.hovered, now, animate && steady && was_visible);
        item.state.hover_progress = node.hover.value;
        pending |= node.hover.Pending();
        renderer.DrawSidebarRow(painter, item, high_contrast, node.use_path_icon ? &node.target.directory : nullptr);
        if (node.pinned) {
            const bool highlighted = high_contrast && enabled && (item.state.selected || item.state.hovered || item.state.pressed);
            const auto color = !enabled ? theme.text_disabled : highlighted ? theme.text_selected : theme.text_secondary;
            painter.DrawGlyph(L"\xE718", D2D1::RectF(rect.right - 22.0f * scale_, rect.top + 8.0f * scale_,
                rect.right - 8.0f * scale_, rect.bottom - 8.0f * scale_), color);
        }
        if (node.Expandable()) {
            node.disclosure.Tick(node.expanded, now, animate && was_visible, BinaryTransition::kDisclosureMs);
            pending |= node.disclosure.Pending();
            auto color = !enabled || node.listing ? theme.text_disabled : node.failed ? theme.danger : theme.text_secondary;
            const auto glyph = D2D1::RectF(disclosure.left + 4 * scale_, disclosure.top + 7 * scale_,
                disclosure.right - 4 * scale_, disclosure.bottom - 7 * scale_);
            D2D1_MATRIX_3X2_F transform;
            dc->GetTransform(&transform);
            dc->SetTransform(D2D1::Matrix3x2F::Rotation(node.disclosure.value * 90.0f,
                D2D1::Point2F((glyph.left + glyph.right) * 0.5f, (glyph.top + glyph.bottom) * 0.5f)) * transform);
            painter.DrawGlyph(L"\xE76C", glyph, color);
            dc->SetTransform(transform);
        }
        if (clipped) dc->PopAxisAlignedClip();
    }
    painter.DrawScrollbar(Scrollbar());
    dc->PopAxisAlignedClip();
    return pending;
}

void FilePickerTree::Reveal(Node* node, bool animate) {
    reveal_after_motion_ = moving_branches_.empty() ? nullptr : node;
    ScrollToRow(node, AnimationTimeMs(), animate);
}

void FilePickerTree::ScrollToRow(Node* node, uint64_t now, bool animate) {
    if (!node) return;
    const auto row = std::find_if(painted_rows_.begin(), painted_rows_.end(),
        [node](const Row& entry) { return entry.node == node; });
    if (row == painted_rows_.end()) return;
    scroll_.Reset();
    const auto rect = RowBounds(*row);
    const float delta = rect.top < bounds_.top ? rect.top - bounds_.top
        : std::max(0.0f, rect.bottom - bounds_.bottom);
    const float viewport = Viewport();
    // A distant target must land in view even when the scroll model caps travel.
    scroll_.ScrollBy(offset_, delta, Maximum(), viewport, now, animate && std::abs(delta) <= viewport);
}

void FilePickerTree::Focus(bool animate) {
    if (!cursor_ && !rows_.empty()) cursor_ = rows_.front();
    Reveal(cursor_, animate);
}

std::optional<FilePickerTree::Target> FilePickerTree::Key(WPARAM key, bool animate) {
    if (rows_.empty()) return {};
    if (!cursor_) cursor_ = rows_.front();
    const int current = static_cast<int>(std::find(rows_.begin(), rows_.end(), cursor_) - rows_.begin());
    const int page = std::max(1, static_cast<int>(Viewport() / (kRowDip * scale_)) - 1);
    int next = current;
    switch (key) {
    case VK_RETURN: case VK_SPACE: return Activate(*cursor_);
    case VK_LEFT:
        if (cursor_->expanded) Toggle(*cursor_, animate);
        else if (cursor_->parent) cursor_ = cursor_->parent;
        break;
    case VK_RIGHT:
        if (!cursor_->expanded) Toggle(*cursor_, animate);
        else if (!cursor_->children.empty()) cursor_ = cursor_->children.front().get();
        break;
    case VK_UP: --next; break;
    case VK_DOWN: ++next; break;
    case VK_PRIOR: next -= page; break;
    case VK_NEXT: next += page; break;
    case VK_HOME: next = 0; break;
    case VK_END: next = static_cast<int>(rows_.size()) - 1; break;
    default: return {};
    }
    if (next != current) cursor_ = rows_[static_cast<size_t>(std::clamp(next, 0, static_cast<int>(rows_.size()) - 1))];
    Reveal(cursor_, animate);
    return {};
}

bool FilePickerTree::OnScrollbar(float x, float y) const {
    return Maximum() > 0 && x >= bounds_.right - kScrollbarDip * scale_ && Contains(bounds_, x, y);
}

FilePickerTree::Node* FilePickerTree::Hit(float x, float y, bool* disclosure) const {
    if (!Contains(bounds_, x, y) || OnScrollbar(x, y)) return nullptr;
    const auto i = FirstRowEndingAfter(y);
    if (i >= painted_rows_.size()) return nullptr;
    const auto& row = painted_rows_[i];
    if (!row.interactive || !Contains(RowBounds(row), x, y)) return nullptr;
    if (disclosure) *disclosure = row.node->Expandable() && Contains(DisclosureBounds(row), x, y);
    return row.node;
}

void FilePickerTree::DragScrollbar(float y, bool high_contrast) {
    const auto thumb = fluent::ScrollbarThumbRect(Scrollbar(), scale_, high_contrast);
    const float travel = Viewport() - (thumb.bottom - thumb.top);
    if (travel > 0.0f) offset_ = Maximum() * std::clamp((y - bounds_.top - drag_offset_) / travel, 0.0f, 1.0f);
}

void FilePickerTree::MouseDown(float x, float y, bool high_contrast) {
    reveal_after_motion_ = nullptr;
    scroll_.Reset();
    pressed_ = Hit(x, y, &pressed_disclosure_);
    if (pressed_) cursor_ = pressed_;
    if (OnScrollbar(x, y)) {
        dragging_ = true;
        const auto thumb = fluent::ScrollbarThumbRect(Scrollbar(), scale_, high_contrast);
        drag_offset_ = y >= thumb.top && y < thumb.bottom ? y - thumb.top : (thumb.bottom - thumb.top) * 0.5f;
        DragScrollbar(y, high_contrast);
    }
}

void FilePickerTree::MouseMove(float y, bool high_contrast) {
    if (dragging_) DragScrollbar(y, high_contrast);
}

std::optional<FilePickerTree::Target> FilePickerTree::MouseUp(float x, float y, bool animate) {
    auto* node = pressed_;
    bool disclosure = false;
    const bool match = node && node == Hit(x, y, &disclosure) && disclosure == pressed_disclosure_;
    CancelPointer();
    if (!match) return {};
    if (disclosure) { Toggle(*node, animate); return {}; }
    return Activate(*node);
}

void FilePickerTree::CancelPointer() {
    pressed_ = nullptr;
    pressed_disclosure_ = false;
    dragging_ = false;
}

void FilePickerTree::Scroll(float wheel_steps, UINT lines, bool animate) {
    reveal_after_motion_ = nullptr;
    const float step = lines == WHEEL_PAGESCROLL ? Viewport() : kRowDip * scale_ * static_cast<float>(lines);
    if (step > 0.0f) scroll_.ScrollBy(offset_, wheel_steps * step, Maximum(), Viewport(), AnimationTimeMs(), animate);
}

bool FilePickerTree::Tick(uint64_t now, bool animate) {
    const bool layout_changed = !moving_branches_.empty();
    if (layout_changed) LayoutRows(now, animate);
    return scroll_.Tick(offset_, Maximum(), now, animate) || layout_changed;
}

void FilePickerTree::Stop() {
    reveal_after_motion_ = nullptr;
    scroll_.Reset();
    Tick(AnimationTimeMs(), false);
    scrollbar_hover_ = {};
    ++draw_frame_;
    CancelPointer();
}

} // namespace pulse::ui
