// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// ui_renderer.h — Full-window Fluent renderer (title bar, toolbar, sidebar, pane, tray).
#pragma once
#include <optional>
#include <span>
#include "../model/content_result_rows.h"
#include "ui_compositor.h"
#include "window_material.h"
#include "fluent_components.h"
#include "shell_icons.h"
#include "view_layout.h"
#include "sort_types.h"
#include "column_strip_layout.h"
#include "panel_metrics.h"
#include "thumbnail_cache.h"
#include "render_caches.h"
#include "row_tag_dots.h"
#include "name_highlight.h"
#include "tab_indicator_animation.h"
#include "tab_close_animation.h"
#include "content_reveal_animation.h"
#include "binary_transition.h"
#include "surface_transition.h"
#include "item_reflow_surface.h"
#include "view_mode_transition.h"
#include "smooth_scroll.h"
#include "preview_handler_host.h"
#include "sysctx_view.h"
#include "../model/builtin_menu_items.h"
#include "../model/details_columns.h"
#include "../model/display_aliases.h"
#include "../model/terminal_preferences.h"
#include "shortcut_settings_model.h"
#include "home_quick_access_settings_model.h"
#include "link_creation_form.h"
#include "file_check_form.h"
#include "../fs/fs_enum.h"
#include "../fs/path_error.h"
#include "../fs/fs_snapshot.h"
#include "../fs/git_status.h"
#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pulse::model { class PlacesCatalog; }
namespace pulse::fs { struct PaneDifferences; }

namespace pulse::ui {

class TerminalSurface;
struct NavigationLayout;
enum class PaneHeaderIcon;

inline constexpr unsigned kSettingsContextExpandedMask = 0x3f00u;
inline constexpr int kSettingsEncodingDropdown = 6;
inline constexpr unsigned kSettingsDefaultExpandedMask = kSettingsContextExpandedMask | 0x3u;
inline constexpr int kSettingsMenuFixedHit = 99990;
inline constexpr int kSettingsMenuRowHit = 100000;
inline constexpr int kSettingsMenuOrderReset = 68;


// Embedded Fluent Color SVG for a Segoe sidebar/toolbar glyph, or 0.
int FluentSvgIdForGlyph(std::wstring_view glyph);

struct TabView {
    std::wstring title;
    bool active = false;
    float x_offset = 0.0f; // slot units: sibling slide during tab reorder
    uint32_t color_rgb = 0; // resolved group color (0 = ungrouped)
    uint32_t marker_rgb = 0; // individual tab identity, independent of its group
    int group = -1;         // index into WindowViewModel::tab_groups
    bool hidden = false;    // member of a collapsed group: zero width, not drawn
    bool pinned = false;    // narrow icon-only slot, left cluster, no close
    bool is_home = false;
    bool is_settings = false;
    const void* identity = nullptr; // stable layout identity across reorder/view-model rebuilds
};

// A named, colored tab group shown as a chip at the start of its run.
struct TabGroupView {
    int id = 0;             // app::TabGroup::id
    std::wstring name;
    uint32_t color_rgb = 0;
    bool collapsed = false;
    float x_offset = 0.0f;  // px: chip slide during collapsed-group reorder
};

struct ListEntryView {
    std::wstring name;
    std::wstring size_text;
    std::wstring date_text;
    std::wstring type_text;
    std::wstring path;
    std::wstring shell_id;
    DWORD attrs = 0;
    uint64_t size_value = 0;
    uint64_t modified_value = 0;
    bool is_dir = false;
    bool is_reparse = false;
    bool cloud_recall = false;
    uint8_t pc_device = 0;
    bool record_only = false;
    bool change_deleted = false;
    bool cut = false;
    bool starred = false;
    std::wstring badge;
    D2D1_COLOR_F badge_color{};
    std::wstring snippet;
};

struct RowPresentationCache {
    fs::SnapshotPtr snapshot;
    std::unordered_map<size_t, ListEntryView> rows;
    std::deque<size_t> order;
};

struct ChangeBadge {
    std::wstring label;
    std::wstring tooltip;
    int count = 0;
    bool has_deleted = false;
    int status = 0; // 0 recent, 1 older, 2 unavailable/scanning/offline
};

struct ChangePopover {
    bool visible = false;
    float x = 0.0f, y = 0.0f;
    std::wstring summary;
    int pane_index = -1, row_index = -1;
};

// One folder listing in the column view (an ancestor or the child column).
struct ColumnStripColumnView {
    std::wstring path;
    std::wstring title;           // caption; empty = last path segment
    fs::SnapshotPtr snapshot;
    // Visible source indices into snapshot (hidden files already filtered).
    std::shared_ptr<const std::vector<int>> rows;
    int highlight_row = -1;       // row on the navigation path (index into rows)
    float scroll_dip = 0.0f;      // used when auto_scroll is false
    bool auto_scroll = true;      // keep highlight_row centered until the user scrolls
    bool loading = false;
    bool error = false;
};

// Column view of a folder pane: ancestors on the left, the regular list in
// the middle, and the selected folder's contents on the right.
struct ColumnStripView {
    bool enabled = false;         // pane toggle state (header button)
    bool eligible = false;        // real folder view that can show columns
    std::vector<ColumnStripColumnView> ancestors; // root -> parent
    // Contents of the single selected folder. Files, multi-selection and no
    // selection show no extra column: the details panel covers those.
    bool has_child = false;
    ColumnStripColumnView child;
    std::vector<float> widths_dip; // see ColumnStripWidthDip
    float scroll_from_right_dip = 0.0f; // ancestor strip scroll (0 = parent visible)
    std::optional<float> ancestor_anchor_left_dip;
    int resize_column = -1;       // column id whose divider is being dragged
    bool hscroll_pressed = false; // ancestor scrollbar thumb is being dragged

    bool Active() const { return enabled && eligible; }
};

struct HomeCardView {
    std::wstring label, detail, path, glyph;
    int group = 0; // libraries, drives, network
    float used_ratio = -1.0f;
    std::wstring shell_icon_path;
};

struct FolderSizeLabel {
    std::wstring text;
    bool manual = false;
};

struct PaneViewModel {
    using FilterMap = std::vector<int>;
    using TagDots = RowTagDots;

    std::wstring path; // Navigation address; empty means This PC. Titles belong in header_text.
    SurfaceMotion navigation_motion = SurfaceMotion::Fade;
    uint64_t navigation_owner = 0, navigation_revision = 0;
    bool is_home = false;
    bool home_loading = false;
    unsigned home_collapsed_mask = 0;
    std::array<float, 3> home_expansion{-1.0f, -1.0f, -1.0f};
    std::vector<HomeCardView> home_cards;
    bool network_discovery_disabled = false;
    std::wstring header_text;
    std::unordered_map<int, ChangeBadge> change_badges;
    std::shared_ptr<const fs::PaneDifferences> comparison;
    bool differences_only = false;
    std::unordered_map<int, FolderSizeLabel> folder_size_labels;
    std::unordered_set<int> folder_size_actions;
    ChangeBadge title_change_badge;
    bool is_changes = false;
    std::wstring change_empty_text, change_status_text;
    std::wstring change_time_label, change_type_label;
    bool change_has_more = false;
    std::wstring filter_text;
    std::wstring filter_error;
    float filter_expand = 0.0f;
    float header_controls_opacity = 1.0f;
    std::wstring banner_title;
    std::wstring banner_message;
    float banner_expansion = -1.0f; // Negative keeps direct/un-ticked view models fully visible.
    std::wstring network_search_root;
    int banner_kind = 0; // 0 info, 1 success, 2 warning, 3 error
    // Derived data is shared with the tab cache. Search views can contain
    // 100k rows, so copying these containers for every animation frame is not
    // acceptable.
    std::shared_ptr<const FilterMap> filter_map;
    std::shared_ptr<const FilterMap> source_to_view;
    std::shared_ptr<const std::vector<DateGroup>> date_groups;
    std::shared_ptr<const FileGroupPositions> file_group_positions;
    std::vector<ListEntryView> entries;
    // Real directory views retain the immutable filesystem snapshot and only
    // materialize visible rows. entries remains available to gallery/tests.
    fs::SnapshotPtr snapshot;
    std::shared_ptr<const model::ContentResultRows> content_results;
    mutable std::shared_ptr<RowPresentationCache> row_cache;
    const model::PlacesCatalog* tag_catalog = nullptr;
    model::DisplayAliasSnapshot display_aliases;
    std::shared_ptr<const std::unordered_set<std::wstring>> cut_names;
    std::shared_ptr<const TagDots> tag_dots;
    bool loading = false;
    bool listing_failed = false;
    fs::PathError listing_error = fs::PathError::None;
    bool search_retaining_results = false;
    bool embedded_picker = false, picker_animation_enabled = true;
    uint64_t picker_projection_revision = 0;
    bool can_go_back = false;
    bool can_go_forward = false;
    bool can_go_up = false;
    bool can_create = false;
    bool is_file_system = false;
    bool show_item_actions = true;
    bool cloud_status_column = false;
    bool git_status_column = false;
    std::shared_ptr<const fs::GitStatuses> git_statuses;
    bool ShowStatusColumn() const { return cloud_status_column || git_status_column; }
    wchar_t GitStatusForRow(const ListEntryView& entry) const {
        if (cloud_status_column || !git_statuses || entry.record_only) return 0;
        const auto status = git_statuses->find(entry.name);
        return status == git_statuses->end() ? 0 : status->second;
    }
    bool curated_order = false;
    bool is_starred = false;
    bool is_recent = false;
    bool is_recycle = false;
    bool is_search = false;   // search results add a display-only 路径 column
    bool flat_view = false;
    bool HasPathColumn() const { return is_search || flat_view; }
    bool UsesConfiguredColumns() const {
        return !HasPathColumn() && details_columns.configured && model::ValidDetailsColumns(details_columns);
    }
    bool is_query_search = false;
    bool is_content_search = false;
    std::wstring search_query;
    std::shared_ptr<const std::vector<std::wstring>> search_snippets;
    int recent_filter = 0;
    size_t recent_total = 0;
    std::wstring date_column_label;
    int selected_index = -1;
    int selected_count = 0;
    uint64_t selection_revision = 0;
    bool all_selected = false;
    const std::unordered_set<int>* selected_indices = nullptr;
    int hover_index = -1;
    bool view_mode_direct = false;
    uint64_t view_mode_revision = 0;
    uint32_t row_action_mask = 7u; // star, open in new tab, more
    int drop_target_index = -1;   // folder row under an OLE drag (accent 2px stroke)
    bool header_drop = false;     // pane title bar is a navigate-to-folder target
    int rename_index = -1;        // name column is in edit mode; do not draw the label
    float scroll_y = 0.0f;
    float scroll_x = 0.0f;
    ViewMode view_mode = ViewMode::Details;
    uint64_t view_generation = 1;
    SortColumn sort_column = SortColumn::Name;
    SortDirection sort_direction = SortDirection::Asc;
    model::SecondarySort secondary_sort;
    GroupMode group_mode = GroupMode::Auto;
    SortDirection group_direction = SortDirection::Desc;
    // Individual column widths in DIPs; zero selects the responsive default.
    // Stored widths: Date, Type, Size, Cloud; search prepends Name.
    std::array<float, 4> details_column_dividers{};
    model::DetailsColumnPrefs details_columns;
    std::array<float, 5> search_column_dividers{};
    bool focused = true;
    bool marquee_active = false;
    D2D1_RECT_F marquee_rect{};
    ColumnStripView column_strip;
    bool projection_loading = false;
    bool projection_identity_rows = false;

    bool IsRowSelected(int index) const {
        if (index < 0) return false;
        if (all_selected) return true;
        if (index == selected_index) return true;
        return selected_indices && selected_indices->contains(index);
    }

    size_t EntryCount() const {
        if (file_group_positions) return static_cast<size_t>(file_group_positions->visible_rows);
        return GroupedEntryCount();
    }

    size_t GroupedEntryCount() const {
        if(content_results) return content_results->Count();
        if (filter_map) return filter_map->size();
        if (!projection_identity_rows && !filter_text.empty()) return 0;
        return snapshot ? snapshot->size() : entries.size();
    }

    int SourceIndex(int view_row) const {
        if (file_group_positions) view_row = file_group_positions->ToGroupedRow(*date_groups, view_row);
        return GroupedSourceIndex(view_row);
    }

    int GroupedSourceIndex(int view_row) const {
        if (view_row < 0) return -1;
        if(content_results) return view_row;
        if (filter_map || (!projection_identity_rows && !filter_text.empty())) {
            if (!filter_map || view_row >= static_cast<int>(filter_map->size())) return -1;
            return (*filter_map)[static_cast<size_t>(view_row)];
        }
        return view_row;
    }

    int ViewIndex(int source_index) const {
        if (source_index < 0) return -1;
        if (file_group_positions) {
            if (!source_to_view || static_cast<size_t>(source_index) >= source_to_view->size()) return -1;
            return file_group_positions->ToVisibleRow(*date_groups, (*source_to_view)[source_index]);
        }
        if (source_to_view) return source_index < static_cast<int>(source_to_view->size())
            ? (*source_to_view)[static_cast<size_t>(source_index)] : -1;
        if (content_results || (!filter_map && (projection_identity_rows || filter_text.empty()))) return source_index;
        if (!filter_map) return -1;
        const auto it = std::lower_bound(filter_map->begin(), filter_map->end(), source_index);
        return it != filter_map->end() && *it == source_index
            ? static_cast<int>(it - filter_map->begin()) : -1;
    }
};

// One clickable breadcrumb segment (display text + its full path).
struct BreadcrumbSegment {
    std::wstring text;
    std::wstring path;
};

// Splits "C:\Users\TestUser" into [{C:\, C:\}, {Users, C:\Users}, ...].
// UNC roots split into a server segment plus a share segment. Pure; unit-tested.
std::vector<BreadcrumbSegment> SplitBreadcrumb(const std::wstring& path,
    std::wstring_view virtual_title = {});

struct SidebarItem {
    std::wstring label;
    std::wstring detail;
    std::wstring icon_glyph;       // Segoe Fluent Icons codepoint string.
    std::wstring fallback_text;
    std::wstring badge;            // e.g. "Git"
    D2D1_COLOR_F badge_color = {};
    D2D1_COLOR_F icon_color = {};
    D2D1_COLOR_F tag_dot = {};
    bool danger = false;
    bool is_tag = false;
    bool show_count = false;
    int count = 0;
    std::wstring path;
    bool is_drive = false;
    float used_ratio = 0.0f;       // For drives: 0..1.
    float y_offset = 0.0f;         // Tags: slide-animation offset added at layout.
    int indent = 0;
    bool status_dot = false;
    D2D1_COLOR_F status_color = {};
    bool editing = false;
    bool expandable = false;
    bool expanded = false;
    bool starred_child = false;
    bool use_path_icon = false;
    std::wstring icon_path; // empty uses the navigation path
    bool transient_project = false;
    bool exiting = false;
    float presence = 1.0f; // Shared opacity and layout fraction for rows in transition.
    float disclosure_progress = -1.0f;
};

enum class SidebarAddAction { None, CreateTag, AddNetwork };

struct SidebarGroup {
    // Logical section id (pulse::app::SidebarSectionId). Collapse/hide masks and
    // the section menus key off this, not off the display position, because the
    // user can reorder the groups by dragging their headers.
    int id = -1;
    std::wstring header;
    std::wstring icon_glyph;       // optional leading icon on the header row
    std::vector<SidebarItem> items;
    bool collapsed = false;
    float expansion = -1.0f;    // Negative uses collapsed; otherwise animated row fraction.
    bool hidden = false;           // Section menu: the group is not laid out at all.
    bool show_when_empty = false;  // Keep an enabled section's header available before it has rows.
    SidebarAddAction add_action = SidebarAddAction::None;
};

// Vertical span a section occupies in the laid-out sidebar (header top through
// the gap after its last row). Hit-testing uses it to attribute a click on the
// empty space below the rows to the section the user aimed at.
struct SidebarGroupBand {
    int group = -1;      // index into WindowViewModel::sidebar
    float top = 0.0f;    // header top (px, client space)
    float bottom = 0.0f; // end of the section's gap (px)
};

// Card stack inside the staging tray panel. Poses arrive pre-animated from
// the app-side state (TickTrayDeck); the renderer maps depth/offsets to one
// shared geometry (TrayStackGeometry), so draw and hit-test never disagree.
struct TrayCardView {
    std::wstring path;
    std::wstring name;
    std::wstring folder;       // parent folder for the third line (display form)
    DWORD attrs = 0;
    bool is_dir = false;
    bool missing = false;
    bool metadata_pending = false;
    bool metadata_unavailable = false;
    bool cut = false;          // staged with Ctrl+X (move intent)
    int batch = -1;            // staging-tray batch index (live cards only)
    int sub = -1;              // item index inside the batch (live cards only)
    uint64_t size = 0;         // item size in bytes (files)
    float depth = 0.0f;        // 0 = top card, 1/2 = peeking layers, 3 = hidden behind
    float hover = 0.0f;        // 0..1 top-card lift + close badge
    float appear = 1.0f;       // 0 = dropping in from above, 1 = settled
    float fly = 0.0f;          // horizontal offset in card widths (throw / tumble)
    float dx = 0.0f;           // gesture offset, DIPs
    float dy = 0.0f;
    float angle = 0.0f;        // rotation, degrees
    float shrink = 1.0f;       // extra scale (tumble)
    float opacity = 1.0f;
    bool ghost = false;        // exiting: drawn, never hit-tested
    bool on_top = false;       // painted above the stack (dragged / flying out)
};

// One smoke puff of the dismiss effect, anchored at the top card's × badge.
struct TrayPuffView {
    float t = 0.0f;            // 0..1 lifetime progress
    float angle = 0.0f;        // radians
    float dist = 0.0f;         // travel, DIPs
    float size = 1.0f;         // final scale
};

struct TrayDeckView {
    std::vector<TrayCardView> cards; // live window (top first) + ghosts
    std::vector<TrayPuffView> puffs;
    int live_count = 0;              // leading non-ghost entries in cards
    int total_count = 0;             // all staged items
    int offset = 0;                  // cyclic index of the top card (newest-first order)
    uint64_t total_size = 0;         // sum over all batches (footer text)
    int batch_count = 0;
    float open = 0.0f;               // 0..1 drag-over highlight
    float spread = 0.0f;             // 0..1 peeking layers fan out (stack hovered)
    float thumb_dip = 48.0f;         // fixed thumbnail edge in DIPs
    int hovered = -1;                // live display index under the cursor (0 = top)
};

// Right-side details panel for the current selection (ui.md §7.2 视图簇).
struct DetailsPanelView {
    bool has_selection = false;
    int multi_count = 0;            // >1 => multi-selection summary mode
    std::wstring name, path, type_text;
    std::wstring subtitle_text;     // under-name line: type · size short form
    bool is_dir = false;
    DWORD attrs = 0;
    bool cloud_online = false;
    int cloud_download_percent = -1;
    uint64_t modified_value = 0;    // thumbnail cache key parts
    uint64_t size_value = 0;
    uint64_t view_generation = 1;
    float scroll_y = 0.0f;
    bool preview_only = false;
    bool preview_enabled = true;    // off: no preview request, placeholder only
    float preview_expansion = 0.0f;
    uint32_t collapsed_mask = 0;    // bit per section: 0基本信息 1属性 2标签 3安全 4其他
    std::wstring location_text, size_text, contains_text;
    std::wstring created_text, modified_text, accessed_text;
    std::wstring attributes_text;
    std::vector<PreviewProperty> preview_properties;
    // Async-fetched meta (details_meta.cpp); empty until ready.
    std::wstring owner_text, permissions_text;
    std::wstring drive_text, fs_text, free_space_text;
    bool size_pending = false;      // folder size still computing
    bool starred = false;
    struct TagChip {
        std::wstring name;
        D2D1_COLOR_F color{};
        int tag_index = -1;         // index into PlacesCatalog::tags
        bool assigned = false;      // current selection already has this tag
    };
    std::vector<TagChip> preset_tags; // full catalog with per-selection state
};

// Interactive rects inside the details panel, shared by draw and hit-test.
struct DetailsHitRects {
    struct Section {
        D2D1_RECT_F header{};
        D2D1_RECT_F content_clip{};
        float expansion = 0.0f;
    };
    D2D1_RECT_F open{}, new_tab{}, copy_path{}, more{}, star{}, rename{};
    D2D1_RECT_F tag_add{}, preview{}, preview_toggle{}, preview_enable{}, cloud_download{};
    D2D1_RECT_F attr_readonly{}, attr_hidden{}, attr_advanced{};
    D2D1_RECT_F security_change{};
    D2D1_RECT_F scroll_clip{};
    std::vector<D2D1_RECT_F> preset_chips;
    std::vector<int> preset_ids;    // tag_index per chip
    std::array<Section, 5> sections; // indexed by collapsed_mask bit
    float content_height_dip = 0.0f; // unclipped content height for wheel clamp
};

struct StatusBarView {
    bool query_active = false;
    bool query_cancellable = false;
    float query_progress = -1.0f; // 0..1 of this query's candidates; negative means unknown.
    std::wstring query_text;
    std::wstring status_text;
    std::wstring selection_text;
    std::wstring hint_text;        // contextual shortcut / hover prompt
    std::wstring task_text;        // active/completed op summary; empty = idle
    float task_progress = -1.0f;   // 0..100; negative hides the operation progress bar.
    std::wstring performance_text; // development diagnostics; empty hides it
    std::wstring performance_compact_text;
};

struct PaneSlotView {
    PaneViewModel pane;
    D2D1_RECT_F rect{};
    bool focused = false;
    bool target = false;
};

struct SplitterView {
    D2D1_RECT_F hit_rect{};
    D2D1_RECT_F parent_bounds{};
    bool vertical = true; // vertical divider between left/right panes
};

struct SettingsRowView {
    std::wstring key;
    bool on = false;
};

struct IndexVolumeRowView {
    std::wstring id;
    std::wstring title;
    std::wstring detail;
    std::wstring state;
    fluent::BadgeKind badge_kind = fluent::BadgeKind::Neutral;
    bool checked = false;
    bool enabled = false;
    bool pending = false;
    uint32_t progress = 0;
};

struct NetworkRootRowView {
    std::wstring path;
    std::wstring detail;
    std::wstring state;
    bool online = false;
    bool building = false;
};

struct DuplicateFileView {
    std::wstring name;
    std::wstring path;
    std::wstring detail;
    bool keep = false;
};

struct DuplicateGroupView {
    std::wstring title;
    std::vector<DuplicateFileView> files;
};
using DuplicateGroupList = std::vector<DuplicateGroupView>;

struct DuplicateDriveView {
    std::wstring label;
    std::wstring root;
    bool selected = false;
};

struct ToolbarCommandView {
    int command = 0;
    std::wstring text, glyph;
    bool enabled = false;
    fluent::MenuPictogram pictogram = fluent::MenuPictogram::None;
    bool selected = false;
    std::wstring icon_path{};
};
struct WindowViewModel {
    std::vector<int> toolbar_order{186, 2, 3, 4, 6, 5, 7};
    std::vector<ToolbarCommandView> toolbar_commands;
    bool can_paste = false;
    bool selection_has_drive_root = false;
    std::optional<std::array<bool, 6>> toolbar_commands_enabled;
    bool archive_view = false;
    bool can_edit_archive = false;
    bool can_empty_recycle = false;
    bool can_group = false;
    std::wstring window_title;
    std::vector<TabView> tabs;
    std::vector<TabGroupView> tab_groups;
    int active_tab = 0;

    bool can_go_back = false;
    bool can_go_forward = false;

    PaneViewModel pane;
    std::vector<PaneSlotView> pane_slots;
    std::vector<SplitterView> splitters;
    std::vector<SidebarGroup> sidebar;
    float sidebar_scroll = 0.0f;
    float sidebar_scrollbar_opacity = 0.0f;
    float sidebar_scrollbar_expand = 0.0f;
    TrayDeckView tray_deck;
    bool staging_tray_enabled = true;
    float staging_tray_presence = -1.0f; // Negative uses the unsampled enabled state.
    bool details_visible = false;   // right details panel toggle (view menu)
    TerminalSurface* terminal = nullptr;
    bool terminal_focused = false;
    bool terminal_close_pressed = false;
    bool details_motion_sampled = false;
    DetailsPanelView details;
    StatusBarView status;
    bool operation_center_open = false;
    int operation_count = 0;
    bool operation_failed = false;

    // OLE drag feedback (1B-2). Indices follow HitTestResult indexing.
    int breadcrumb_hover = -1;    // placed segment under the mouse
    int breadcrumb_drop = -1;     // placed segment under a drag
    int sidebar_drop_index = -1;  // sidebar item under a drag
    // Tag drag-reorder gesture (group/item = dragged tag, tag_drag_y = cursor).
    int tag_drag_group = -1;
    int tag_drag_item = -1;
    float tag_drag_y = 0.0f;
    float tag_gap_line_y = 0.0f; // insertion indicator position (px, 0 = hidden)
    // Sidebar section header drag: the id-identified section floats, the rest
    // stay put, and the insertion line marks the slot it would land in.
    int sidebar_group_drag_id = -1;
    float sidebar_group_gap_line_y = 0.0f; // px, 0 = hidden
    // Quick-access pin drag: the dragged row (layout index) plus its own
    // insertion line.
    int sidebar_pin_drag_index = -1;
    float sidebar_pin_gap_line_y = 0.0f; // px, 0 = hidden
    // Drag previews keep the original slots until release.
    int tab_drag_index = -1;
    int tab_drag_count = 1;
    float tab_drag_lift = 0;
    float tab_drop_line = -1;
    int tab_group_target = 0;
    int tab_split_candidate = -1;
    float tab_split_progress = 0;
    int tab_split_target = -1;
    bool tray_drop = false;       // staging tray under a drag
    std::wstring drag_badge;      // action badge text near the cursor
    float drag_badge_x = 0.0f;
    float drag_badge_y = 0.0f;
    int hover_region = 0;         // numeric HitTestResult::Region
    int hover_control_index = -1;
    int hover_sub_index = -1;
    std::wstring tooltip_text;
    ChangePopover change_popover;
    float tooltip_x = 0.0f;
    float tooltip_y = 0.0f;

    bool focused = true;
    bool maximized = false;
    bool dark = false;
    bool backdrop_enabled = false;
    WindowEffect window_effect = WindowEffect::MicaAlt;
    std::wstring background_image;
    int wallpaper_visibility = 50; // image visibility, 0..100 percent
    std::wstring settings_accent_hex;
    bool settings_accent_system = false;
    int wallpaper_blur = 1;  // image mode: 0 off, 1 light, 2 strong
    bool safe_mode = false;
    bool address_editing = false;
    bool address_searching = false;
    bool address_search_current = false;
    bool address_search_content = false;
    bool address_search_scope_open = false;
    bool address_search_options_open = false;
    bool settings_search_pinyin = true;
    bool settings_global_search_enabled = false;
    bool settings_global_search_capturing = false;
    std::wstring settings_global_search_hotkey;
    std::wstring settings_global_search_error;
    std::wstring settings_content_summary;
    std::wstring settings_content_encoding;
    bool address_search_has_text = false;
    std::wstring address_search_text;
    std::wstring address_search_placeholder;
    float address_search_animation = 0.0f;
    float address_path_animation = 0.0f;
    std::wstring address_path_closing_text;
    float address_scope_animation = 0.0f;
    bool filter_editing = false;
    bool splitter_pressed = false;
    bool details_resize_pressed = false;
    bool column_resize_pressed = false;
    int hover_pane_index = -1;

    struct ContentFolderView { std::wstring path, status; bool error = false; };
    std::vector<ContentFolderView> settings_content_folders;
    bool settings_content_paused = false;
    bool settings_content_instant = false;
    unsigned settings_expanded = kSettingsDefaultExpandedMask;
    int settings_theme = 0; // system, light, dark
    bool settings_open = false;
    int settings_page = 0; // 0 appearance, 1 search/index, 2 context, 3 about, 4 duplicates, 5 system menu, 6 files, 7 tabs, 8 startup, 9 operations, 10 shortcuts, 11 quick access, 12 create link, 13 file verification
    LinkCreationView settings_link_creation;
    FileCheckView settings_file_check;
    std::vector<ShortcutSettingsRow> settings_shortcuts;
    std::wstring settings_shortcut_filter;
    bool settings_shortcut_filter_focused = false;
    uint32_t settings_home_access_hidden = 0;
    std::vector<HomeQuickAccessSettingsRow> settings_home_access_folders;
    float settings_scroll = 0.0f;
    int settings_focus_region = 0, settings_focus_index = -1, settings_focus_sub_index = -1;
    std::wstring settings_focus_key;
    int settings_pressed_region = 0, settings_pressed_index = -1, settings_pressed_sub_index = -1;
    D2D1_RECT_F settings_pressed_bounds{};
    int settings_terminal_shell = 0;
    model::TerminalPreferences settings_terminal_display;
    bool settings_launch_on_startup = false;
    bool settings_text_compare = false;
    bool settings_close_last_tab_window = false;
    bool settings_keep_running = false;
    bool settings_show_hidden_files = false;
    bool settings_show_protected_os_files = false;
    bool show_pinned_tab_names = true;
    bool vertical_tabs = false;
    bool settings_list_smart_date = true;
    bool settings_list_zebra_rows = true;
    bool settings_list_size_bar = false;
    bool settings_auto_folder_size = true;
    int settings_image_folder_view = 1;
    int settings_folder_sort = 0; // 0 folders first, 1 follow direction, 2 mixed
    bool settings_open_folders = false;
    bool settings_take_over_win_e = false;
    bool settings_take_over_this_pc = false;
    bool settings_explorer_takeover = false;
    bool settings_file_dialog_takeover = false;
    bool settings_file_dialog_bridge = false;
    bool settings_system_pending = false;
    std::wstring settings_system_status;
    bool settings_blank_click_go_back = false;
    bool settings_lock_window_size = false;
    bool settings_new_tab_home = false;
    int settings_external_open_mode = 0;
    bool settings_change_tracking = false;
    int settings_change_days = 3;
    int settings_row_height = 34; // current row-height pref (DIPs) for density radios
    int settings_text_render = 0; // 0 auto, 1 sharp, 2 smooth
    int settings_language = 0;    // 0 system, 1 zh-CN, 2 en-US
    std::vector<SettingsRowView> settings_items;
    int settings_context_tab = 0;
    uint32_t settings_builtin_hidden = 0;
    size_t settings_builtin_first = 0;
    model::BuiltinMenuOrder settings_builtin_order[static_cast<size_t>(model::BuiltinMenuSurface::Count)];
    int settings_menu_drag = -1;
    float settings_menu_drag_pos = 0, settings_menu_drag_grab = 0;
    std::shared_ptr<const SysCtxView> settings_sysctx;
    bool settings_index_service = false;
    bool settings_index_installed = false;
    std::wstring settings_index_status;
    std::wstring settings_index_path;
    std::wstring settings_index_storage_status;
    std::wstring settings_configuration_path;
    std::wstring settings_configuration_status;
    bool settings_storage_pending = false;
    bool settings_index_migrating = false;
    std::wstring settings_index_error;
    std::vector<IndexVolumeRowView> settings_index_volumes;
    std::vector<std::wstring> settings_index_excluded_paths;
    std::vector<NetworkRootRowView> settings_network_roots;
    std::wstring settings_version;
    std::vector<std::pair<std::wstring, std::wstring>> settings_about_rows; // label, value
    bool settings_diagnostics_exporting = false;
    bool settings_transfer_busy = false;
    bool settings_transfer_pending = false;
    std::wstring settings_transfer_status;
    bool settings_show_performance = false;
    int dup_scope = 0;
    std::wstring dup_folder;
    std::vector<DuplicateDriveView> dup_drives;
    int dup_min_size = 0;
    bool dup_skip_small_files = true;
    bool dup_scanning = false;
    bool dup_can_scan = false;
    bool dup_can_recycle = false;
    uint64_t dup_result_epoch = 0;
    bool dup_show_progress = false;
    bool dup_progress_indeterminate = false;
    float dup_progress_value = 0.0f;
    float dup_animation = 0.0f;
    std::wstring dup_status;
    std::wstring dup_speed;
    std::wstring dup_hint;
    std::wstring dup_empty;
    bool dup_show_delete_all = false;
    std::wstring dup_delete_all;
    std::shared_ptr<const DuplicateGroupList> dup_groups;
    std::span<const DuplicateGroupView> DuplicateGroups() const {
        if (!dup_groups) return {};
        return *dup_groups;
    }
};

inline constexpr UINT kTooltipDelayMs = 150;

struct TooltipTarget {
    std::wstring_view text;
    D2D1_POINT_2F point{};
    int region = 0;
    int index = -1;
    int sub_index = -1;
    bool suppressed = false;

    static TooltipTarget FromWindow(const WindowViewModel& vm);
};

struct HitTestResult {
    enum Region {
        None,
        Tab,
        TabClose,
        TabNew,
        TabGroup,
        TabScrollLeft,
        TabScrollRight,
        ThemeToggle,
        SettingsButton,
        HomeButton,
        HomeCard,
        HomeGroup,
        HomeCustomize,
        HomeNetworkSettings,
        Minimize,
        Maximize,
        Close,
        NavBack,
        NavForward,
        NavUp,
        NavRefresh,
        NewButton,
        CustomToolbarCommand,
        Cut,
        Copy,
        Paste,
        Rename,
        Delete,
        Properties,
        Extract,
        ExtractAll,
        ArchiveAdd,
        ArchiveDelete,
        EmptyRecycle,
        SplitButton,
        DetailsToggle,
        PaneMediumIcons,
        PaneViewButton,
        PaneDetails,
        ToolbarSort,
        ToolbarGroup,
        ToolbarMore,
        OperationCenter,
        AddressBar,
        AddressSearch,
        AddressSearchInput,
        AddressSearchScope,
        AddressSearchMode,
        AddressSearchContent,
        AddressSearchOptions,
        ContentIndexManage,
        NetworkSearchAdd,
        SettingsContentIndex,
        SettingsFind, SettingsDisclosure, SettingsTheme, SettingsDropdown,
        SettingsContentAction,
        AddressSearchClear,
        AddressSearchClose,
        BreadcrumbSegment,
        ColumnHeader,
        ColumnDivider,
        FilterBox,
        FilterClear,
        Splitter,
        Scrollbar,
        Row,
        ChangeBadge,
        ChangeOpen,
        ChangeTimeFilter,
        ChangeTypeFilter,
        ChangeMore,
        Pane,
        FileGroupHeader,
        PaneHeader,               // split-pane title strip (path + nav/view)
        SidebarHeader,
        SidebarHeaderAction,
        SidebarItem,
        SidebarItemExpand,
        SidebarBlank,             // empty space in the sidebar: section menu
        TrayRelease,
        TrayClose,
        TrayItemRemove,
        TrayCard,
        TrayClear,
        RowStar,
        RowFolderSize,
        RowNewTab,
        RowMore,
        RecentFilter,
        RecentClear,
        PaneEmptyNewFolder,
        PaneEmptyNewMenu,
        PaneEmptyRetry,
        PaneErrorGoUp,
        PaneErrorCopyDetails,
        DetailsOpen,
        DetailsStar,
        DetailsMore,
        DetailsRename,
        DetailsTagAdd,
        DetailsNewTab,
        DetailsCopyPath,
        DetailsSection,
        DetailsAttrToggle,
        DetailsSecurityChange,
        DetailsPresetTag,
        DetailsPreview,
        DetailsPreviewToggle,
        DetailsPreviewEnable,   // preview pane on/off chip inside the well
        DetailsCloudDownload,
        DetailsResize,
        TerminalBody,
        TerminalClose,
        StatusBar,
        StatusBarTask,
        StatusBarCancelSearch,
        SettingsNav,
        SettingsSysCtx,
        SettingsCtxPivot,
        SettingsToggle,
        SettingsGlobalSearchHotkey,
        SettingsChangeDays,
        SettingsRestore,
        SettingsAccent,
        SettingsEffect,
        SettingsWallpaper,
        SettingsDensity,
        SettingsTextRender,
        SettingsFolderSort,
        SettingsImageFolderView,
        SettingsLanguage,
        SettingsIndexVolume,
        SettingsIndexAction,
        SettingsConfigurationAction,
        SettingsIndexExcludeAction,
        SettingsIndexExcludeRemove,
        SettingsNetworkAction,
        SettingsNetworkRemove,
        SettingsDiagnosticsAction,
        SettingsCreateLink,
        SettingsFileCheck,
        SettingsAboutAction,   // 0 copy info, 1 project page
        SettingsDupScope,
        SettingsDupDrive,
        SettingsDupBrowse,
        SettingsDupScan,
        SettingsDupCancel,
        SettingsDupMinSize,
        SettingsDupSkipSmallFiles,
        SettingsDupKeep,
        SettingsDupOpen,
        SettingsDupGroupDelete,
        SettingsDupGroupIgnore,
        SettingsDupDeleteAll,
        SettingsShortcut,
        SettingsHomeQuickAccess,
        SearchFilter,
        TrayPrev,                 // staging tray footer: previous card
        TrayNext,                  // staging tray footer: next card (top card to the back)
        PaneColumnLayout,
        ColumnStripRow,      // index = row, sub_index = column id
        ColumnStripDivider,  // sub_index = column id
        ColumnStripBlank,    // sub_index = column id
        ColumnStripHScroll,  // ancestor strip scrollbar
        SettingsWallpaperLook,
        SettingsWallpaperBlur,
    } region = None;
    SidebarAddAction sidebar_action = SidebarAddAction::None;
    int index = -1;          // tab/row/sidebar item/tray batch/tray item.
    int sub_index = -1;      // tray item inside batch, breadcrumb segment.
    int pane_index = -1;     // leaf in pane_slots, or -1 outside the content area.
    // Sidebar hits: the logical section (SidebarSectionId) and the row inside it,
    // so dragging can tell a pinned row from a section's own row.
    int sidebar_section = -1;
    int sidebar_item = -1;
    std::optional<SortColumn> column;
    std::wstring path;
    // Name of the hovered sidebar row or section. The collapsed rail shows icons
    // only, so its tooltips read this.
    std::wstring label;
    D2D1_RECT_F control_bounds{};
};

class MainRenderer {
    friend struct FilenameRenderTest;
    friend struct PaneHeaderIconTest;
    friend struct FolderSizesUiTest;
    friend struct ColumnResizeUiTest;
    friend struct ContentRevealUiTest;
    friend struct NavigationMotionUiTest;
    friend struct AdditionalMotionUiTest;
    friend struct ItemReflowUiTest;
    friend struct InteractionFeedbackUiTest;
    friend struct TabIndicatorUiTest;
    friend struct SurfaceScrollUiTest;
    friend struct TooltipMotionUiTest;
    friend struct TrayCardMotionTest;
    friend struct StagingTrayMotionTest;
    friend struct EmptyStateRenderTest;
    friend struct PreviewVisibilityTest;
public:
    MainRenderer();
    explicit MainRenderer(RenderCaches& caches);
    ~MainRenderer();
    RenderCaches& Caches() noexcept { return caches_; }
    std::shared_ptr<ThumbnailCache> SharedThumbnailCache() const { return thumbnail_cache_owner_; }

    void SetScale(float scale);
    void SetCompositor(Compositor* comp);
    void RefreshMotionPreferences();
    bool MotionEnabled() const { return motion_enabled_; }
    // Returns only asynchronously decoded dimensions; never opens an image here.
    SIZE BackgroundImageSize(const std::wstring& path);
    void InvalidateTypography();
    void SetIconNotifyWindow(HWND hwnd);
    void SetToolbarOrder(const std::vector<int>& order) { toolbar_order_ = order; }
    // In vertical mode the navigation row shares the caption, leaving just
    // the command row below it. ToolbarTop is the origin for two-row layouts.
    float ToolbarHeight() const { return VerticalTabs() ? toolbar_height_ * 0.5f : toolbar_height_; }
    float ToolbarTop() const { return title_bar_height_ + ToolbarHeight() - toolbar_height_; }
    NavigationLayout NavigationBar(float window_width) const;
    void InvalidateShellIcon(const std::wstring& path) { icon_cache_.Invalidate(path); }
    void NotifyPreviewActivate(bool active) { preview_handler_.NotifyAppActivate(active); }
    void ReleaseHiddenWindowResources();
    void NotifyPreviewOwnerMoved() { preview_handler_.Reposition(); }

    // Layout metrics (DIPs).
    float TitleBarHeight() const { return title_bar_height_; }
    // EffectiveSidebarWidth is the content origin, including the optional tab column.
    float EffectiveSidebarWidth(float window_width) const;
    float VerticalTabsWidth(float window_width) const;
    float VerticalTabsMaxWidthDip(float window_width) const;
    void SetVerticalTabsWidthDip(float width) { vertical_tabs_width_dip_ = width; }
    float StatusHeight() const { return status_height_; }
    float NavigationWidth(float window_width) const;
    D2D1_RECT_F SidebarHomeRect(float window_width) const;
    void SetSidebarWidthDip(float width) {
        sidebar_width_dip_ = std::clamp(width, kSidebarMinWidthDip, kPanelWidthMaxDip);
        sidebar_width_ = sidebar_width_dip_ * scale_;
    }
    float PaneHeaderHeight() const { return pane_header_height_; }
    float ColumnHeaderHeight() const { return column_header_height_; }
    float RowHeight() const { return row_height_; }
    float ListRowHeightDip(const PaneViewModel& vm) const;
    // Same, but aware of the two-line (name + path) narrow search layout.
    float ListRowHeightDip(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    // File-list row height preference (DIPs); survives SetScale recompute.
    void SetRowHeightDip(float dip) {
        row_height_dip_ = std::clamp(dip, 24.0f, 48.0f);
        row_height_ = row_height_dip_ * scale_;
    }
    float Margin() const { return margin_; }

    // Right details panel: toggled from the view menu; ContentRect shrinks.
    void SetDetailsPanelVisible(bool visible) {
        if (details_visible_ && !visible) preview_handler_.Hide();
        details_visible_ = visible;
        if (!visible) {
            details_section_motion_ = {};
            EndDetailsPreviewPan();
            details_preview_ready_ = false;
            details_scroll_x_.Reset();
            details_scroll_y_.Reset();
        }
    }
    // Preferred width, capped by the window so the file list keeps a usable width.
    float DetailsPanelWidth(float window_w) const;
    void TickDetailsPanelAnimation(uint64_t now, float window_width, bool animate);
    void TickDetailsSections(const WindowViewModel& vm, uint64_t now, float window_width, bool animate);
    void SetDetailsPanelWidth(float width_dip) {
        details_width_ = std::clamp(width_dip, kDetailsMinWidthDip, kPanelWidthMaxDip);
    }
    void SetTerminalPanelVisible(bool visible) { terminal_visible_ = visible; }
    void ClearSidePanelSnapshot() { details_exit_commands_.reset(); }
    void SetTerminalPanelWidth(float width_dip) {
        terminal_width_ = std::clamp(width_dip, kDetailsMinWidthDip, kPanelWidthMaxDip);
    }
    void SnapTerminalPanel() {
        details_open_motion_.Tick(true, 0, false, 220);
        terminal_mode_motion_.Tick(true, 0, false, 220);
    }
    bool TerminalFits(float window_w) const { return window_w >= kTerminalVisibleWindowDip * scale_; }
    D2D1_RECT_F TerminalBodyRect(float w, float h) const;
    D2D1_RECT_F TerminalCloseRect(float w, float h) const;
    // Splitter drag limits in DIPs for the current window size.
    float SidebarMaxWidthDip(float window_w) const;
    float DetailsMaxWidthDip(float window_w) const;
    // Unclipped content height (DIPs) of the details panel, for wheel clamping.
    float DetailsContentHeightDip(const WindowViewModel& vm, float w, float h);
    bool CachedPreviewProperties(const std::wstring& path, uint64_t modified, uint64_t size,
                                 std::vector<PreviewProperty>& properties) {
        return thumbnail_cache_.CachedProperties(path, modified, size, properties);
    }
    D2D1_RECT_F DetailsPanelRect(float w, float h) const;

    D2D1_RECT_F ContentRect(float w, float h) const;
    D2D1_RECT_F PaneListRect(const D2D1_RECT_F& pane_bounds, float extra_top = 0.0f,
                             ViewMode mode = ViewMode::Details) const;
    D2D1_RECT_F PaneListRect(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    D2D1_RECT_F FilterBoxRect(const D2D1_RECT_F& pane_bounds,
                              float expand = 1.0f, bool recycle = false) const;
    D2D1_RECT_F PaneSplitButtonRect(const D2D1_RECT_F& pane_bounds) const;
    D2D1_RECT_F PaneHeaderTextRect(const D2D1_RECT_F& pane_bounds) const;
    D2D1_RECT_F PaneMediumIconsRect(const D2D1_RECT_F& pane_bounds,
                                    float filter_expand = 1.0f) const;
    D2D1_RECT_F PaneViewButtonRect(const D2D1_RECT_F& pane_bounds,
                                   float filter_expand = 1.0f) const;
    D2D1_RECT_F PaneDetailsRect(const D2D1_RECT_F& pane_bounds,
                                     float filter_expand = 1.0f) const;
    // Column view geometry for a pane. When active, PaneBodyBounds replaces
    // the pane bounds for the regular list (header stays full width).
    ColumnStripLayout ColumnStripGeometry(const PaneViewModel& vm,
                                          const D2D1_RECT_F& pane_bounds) const;
    D2D1_RECT_F PaneBodyBounds(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    float ColumnStripScrollPx(const ColumnStripColumnView& column, float view_h) const;
    float ColumnStripMaxScrollPx(const ColumnStripColumnView& column, float view_h) const;
    // Height of the scrolling row area inside a column rect (below its caption).
    float ColumnStripViewHeight(const D2D1_RECT_F& column_rect) const;
    // Horizontal scrollbar of the ancestor strip; false when it does not overflow.
    bool ColumnStripHScrollRects(const ColumnStripLayout& layout, D2D1_RECT_F& track,
                                 D2D1_RECT_F& thumb) const;
    D2D1_RECT_F FilterEditRect(const D2D1_RECT_F& pane_bounds,
                               float expand = 1.0f, bool has_text = false, bool recycle = false) const;
    D2D1_RECT_F FilterClearRect(const D2D1_RECT_F& pane_bounds, float expand) const;

    bool BeginDetailsPreviewPan(float x, float y);
    void MoveDetailsPreviewPan(float x, float y);
    void EndDetailsPreviewPan() { details_preview_dragging_ = false; details_preview_drag_pending_ = false; }
    bool DetailsPreviewDragging() const { return details_preview_dragging_; }
    bool DetailsPreviewPointerActive() const { return details_preview_dragging_ || details_preview_drag_pending_; }
    bool CanDetailsPreviewPan() const { return details_preview_ready_; }
    bool DetailsPreviewAnimating() const { return details_content_animating_; }
    bool TickDetailsPreview(ULONGLONG now) {
        if (details_zoom_label_until_ && now >= details_zoom_label_until_) {
            details_zoom_label_until_ = 0;
            return true;
        }
        return false;
    }
    ULONGLONG DetailsPreviewDeadline() const { return details_zoom_label_until_; }
    void ScrollDetailsPreview(float steps, float x, float y, bool horizontal = false);
    void ToggleDetailsPreviewFit(float x, float y);

    using ColumnKind = model::DetailsColumnKind;
    // Details columns in display order. Name is always first; Cloud precedes Date; Path only in
    // wide search views; Type then Date are dropped first when space is short.
    struct DetailsColumnLayout {
        float left = 0.0f;
        float right = 0.0f;
        float cloud_left = 0.0f;
        float cloud_width = 0.0f;
        std::array<float, model::kDetailsColumnCount> widths{};
        std::array<ColumnKind, model::kDetailsColumnCount> kinds{ColumnKind::Name, ColumnKind::Date,
                                        ColumnKind::Type, ColumnKind::Size, ColumnKind::Size};
        int count = 4;
        // Narrow search view: the folder path is drawn under the name.
        bool two_line = false;

        float DividerX(int index) const {
            float x = left;
            for (int i = 0; i <= index && i < count; ++i)
                x += widths[static_cast<size_t>(i)];
            return x;
        }
        int IndexOf(ColumnKind kind) const {
            for (int i = 0; i < count; ++i)
                if (kinds[static_cast<size_t>(i)] == kind) return i;
            return -1;
        }
        bool Has(ColumnKind kind) const { return IndexOf(kind) >= 0; }
        float Left(ColumnKind kind) const {
            const int i = IndexOf(kind);
            return i <= 0 ? left : DividerX(i - 1);
        }
        float Width(ColumnKind kind) const {
            const int i = IndexOf(kind);
            return i < 0 ? 0.0f : widths[static_cast<size_t>(i)];
        }
    };
    // Content-fitted metadata widths (DIP) measured from the current font,
    // language, DPI and date format; independent of row data so layout,
    // hit testing and painting always agree.
    struct ColumnAutoWidths { float date = 130.0f, type = 128.0f, size = 90.0f; };
    ColumnAutoWidths AutoColumnWidths() const;
    float TypeChipWidthDip(const std::wstring& chip) const;
    // Cached max(LumaText, DWrite) advance for list cells (small=true: SmallFormat).
    float CellTextWidth(const std::wstring& text, bool small_text = false) const;
    float ConfiguredColumnMinimumWidth(ColumnKind kind) const;
    void SetListStyle(bool smart_date, bool zebra, bool size_bar) {
        list_smart_date_ = smart_date; list_zebra_ = zebra; list_size_bar_ = size_bar;
        auto_widths_scale_ = -1.0f;
    }
    bool ListSmartDate() const { return list_smart_date_; }
    // Columns shown by the last painted Details header of a pane: bit
    // (1 << ColumnKind), plus bit 31 for the two-line search layout. 0 = unknown.
    uint32_t PaintedColumnMask(int pane_index) const {
        return pane_index >= 0 && pane_index < static_cast<int>(painted_columns_.size())
            ? painted_columns_[static_cast<size_t>(pane_index)] : 0u;
    }
    bool NameWasTruncated(const std::wstring& path, int pane_index = 0) const {
        if (pane_index < 0 || pane_index >= static_cast<int>(painted_name_truncation_.size())) return true;
        const auto& names = painted_name_truncation_[static_cast<size_t>(pane_index)];
        const auto found = names.find(path);
        return found == names.end() || found->second;
    }
    // Double-click on a divider: drop the manual widths on both sides so the
    // columns return to their fitted widths.
    void AutoFitColumnDivider(const D2D1_RECT_F& pane_bounds,
                              std::array<float, 4>& dividers, bool search_view,
                              std::array<float, 5>& search_dividers, int divider_index,
                              bool cloud_status = false) const;
    DetailsColumnLayout DetailsColumns(
        const D2D1_RECT_F& pane_bounds,
        const std::array<float, 4>& dividers = {},
        bool search_view = false,
        const std::array<float, 5>& search_dividers = {},
        bool cloud_status = false) const;
    DetailsColumnLayout DetailsColumns(const D2D1_RECT_F& pane_bounds,
                                       const PaneViewModel& vm) const;
    void HitTestColumnHeader(const PaneViewModel& pane, const D2D1_RECT_F& bounds,
                             float x, HitTestResult& hit) const;
    struct ColumnWidths {
        std::array<float, 4>& details;
        std::array<float, 5>& paths;
        model::DetailsColumnPrefs& configured;
        void ApplyLayout(model::DetailsColumnPrefs layout);
    };
    // Keep the original geometry, never a reference to a tab or a transient view model.
    struct ColumnResize {
        enum class Mode { Details, Paths, Configured };
        DetailsColumnLayout layout;
        Mode mode = Mode::Details;
        int divider = -1;
        float last_x = 0.0f;
        bool moved = false;
        bool Active() const { return divider >= 0; }
    };
    ColumnResize BeginColumnResize(const D2D1_RECT_F& bounds, const PaneViewModel& pane,
                                   int divider, float x) const;
    void ResizeColumn(ColumnResize& drag, float x, ColumnWidths widths) const;
    void AutoFitColumn(const D2D1_RECT_F& bounds, const PaneViewModel& pane,
                       int divider, ColumnWidths widths) const;
    std::array<float, 4> ResizeDetailsColumnDivider(
        const D2D1_RECT_F& pane_bounds,
        const std::array<float, 4>& dividers,
        int divider_index, float cursor_x, bool cloud_status = false) const;
    std::array<float, 5> ResizeSearchColumnDivider(
        const D2D1_RECT_F& pane_bounds,
        const std::array<float, 5>& dividers,
        int divider_index, float cursor_x, bool cloud_status = false) const;

    D2D1_RECT_F NameCellRect(const D2D1_RECT_F& pane_bounds, int view_row, float scroll_y,
                             float extra_top = 0.0f, ViewMode mode = ViewMode::Details,
                             float scroll_x = 0.0f, size_t item_count = 0,
                             const std::array<float, 4>& column_dividers = {},
                             bool search_view = false,
                             const std::array<float, 5>& search_dividers = {},
                             float row_height_px = 0.0f,
                             const std::vector<DateGroup>* date_groups = nullptr) const;
    bool PointInItemName(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds,
                         int source_index, float x, float y) const;
    // Exact geometry of the Fluent frame drawn for the rename row; the hosted
    // EDIT control is placed inside this rect (must stay in sync with DrawList).
    D2D1_RECT_F RenameFieldRect(const PaneViewModel& vm, const D2D1_RECT_F& list,
                                int source_index);
    D2D1_RECT_F SidebarRect(float w, float h) const;
    D2D1_RECT_F SidebarSettingsRect(float w, float h) const;
    D2D1_RECT_F StagingTrayRect(const WindowViewModel& vm, float w, float h) const;
    D2D1_RECT_F ToolbarRect(float w) const;
    D2D1_RECT_F AddressBarRect(float w) const;
    D2D1_RECT_F SearchBarRect(float w) const;
    D2D1_RECT_F NewCommandRect(float w) const;
    D2D1_RECT_F SplitCommandRect(float w) const;
    void DrawAddressSearchChrome(const WindowViewModel& vm, float w, const Theme& theme);
    float NewButtonWidthPx(bool compact) const;
    float EmptyRecycleButtonWidthPx(bool recycle) const;

    // One placed breadcrumb segment (after left-truncation to fit the bar).
    struct BreadcrumbPlaced {
        D2D1_RECT_F rc{};
        std::wstring text;
        std::wstring path;
        std::wstring full_text;
    };
    // Shared by DrawToolbar, HitTest and the drop-target logic so the three
    // can never disagree about segment positions.
    void BreadcrumbLayout(const PaneViewModel& vm, float w,
                          std::vector<BreadcrumbPlaced>& out) const;

    void Render(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    D2D1_RECT_F FileRowsRect(D2D1_RECT_F bounds, ViewMode mode) const;
    void DrawSidebarRow(fluent::Painter& painter, fluent::SidebarItemSpec row, bool high_contrast,
        const std::wstring* folder_path = nullptr, const std::wstring& fallback = {});
    ViewLayout MakeFileLayout(const PaneViewModel& vm, const D2D1_RECT_F& rows,
                              float scroll_x, float scroll_y, bool paint_groups = false) const;
    int FileItemFromPoint(const PaneViewModel& vm, const ViewLayout& layout, const D2D1_RECT_F& rows,
                          float x, float y) const;
    D2D1_RECT_F EmbeddedFileItemRect(const PaneViewModel& vm, const ViewLayout& layout,
                                     const D2D1_RECT_F& rows, int row) const;
    bool FileScrollbarGeometry(const ViewLayout& layout, const D2D1_RECT_F& rows,
                                float offset, D2D1_RECT_F& track, D2D1_RECT_F& thumb) const;
    void DrawEmbeddedFileView(const PaneViewModel& vm, const D2D1_RECT_F& bounds,
                              const Theme& theme, bool focused, float scrollbar_hover,
                              int hover_divider, bool resizing,
                              SurfaceTransition& navigation, const std::wstring& navigation_key,
                              bool animate, const std::function<void()>& draw_feedback);
    void DrawTooltip(const TooltipTarget& target, const D2D1_RECT_F& rect,
                     const Theme& theme, uint64_t now, bool animate = true);
    void ResetTooltip();
    bool EmbeddedFileItemsMoving() const {
        return view_mode_transitions_[0].Pending() || item_reflow_surfaces_[0].Pending();
    }
    void InvalidateWallpaper() { material_.Invalidate(); }

    HitTestResult HitTest(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                          float x, float y) const;
    // The caller owns the premultiplied bitmap.
    HBITMAP CreateTabPreview(const std::wstring& title, const std::wstring& action, const Theme& theme);
    HBITMAP CreateDragPreview(const PaneViewModel& pane, int index, const Theme& theme);
    float SettingsMenuRowStart(const WindowViewModel& vm, const D2D1_RECT_F& rect, int item);
    model::BuiltinMenuOrder SettingsMenuDropOrder(const WindowViewModel& vm, const D2D1_RECT_F& rect, float x, float y);
    float SysCtxPreviewItemTop(const WindowViewModel& vm, const D2D1_RECT_F& rect, int item);
    int SysCtxDropZone(const WindowViewModel& vm, const D2D1_RECT_F& rect, float x, float y);

    bool PaneScrollbarGeometry(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds,
                               D2D1_RECT_F& track, D2D1_RECT_F& thumb, float& max_scroll) const;
    float MaxScrollForPane(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    float MaxScrollXForPane(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    D2D1_RECT_F ItemRectInPane(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds,
                               int view_index) const;
    ViewLayout MakePaneLayout(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const;
    std::pair<int, int> VisibleRangeInPane(const PaneViewModel& vm,
                                           const D2D1_RECT_F& pane_bounds) const;
    int ItemFromPointInPane(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds,
                            float x, float y) const;
    // Current layout rect of a tag sidebar slot (for drag-reorder geometry).
    bool TagItemRect(const WindowViewModel& vm, float w, float h, int group, int item,
                     D2D1_RECT_F* out) const;
    // Current layout rect of a row, addressed by logical section id + row index
    // (for the quick-access pin drag).
    bool SidebarRowRect(const WindowViewModel& vm, float w, float h, int section_id, int item,
                        D2D1_RECT_F* out) const;
    // Vertical span of every laid-out sidebar section, in display order (for the
    // section header drag).
    void SidebarGroupBands(const WindowViewModel& vm, float window_w, float window_h,
                           std::vector<SidebarGroupBand>& out) const;
    // Reuse the current geometry for all neighbors in one drag decision.
    struct TabStripMetrics {
        // Item spans, drag positions and motion run along X or, for sidebar tabs, Y.
        bool vertical = false;
        D2D1_RECT_F SpanRect(float start, float end) const {
            return vertical ? D2D1::RectF(y, start, y + h, end)
                            : D2D1::RectF(start, y, end, y + h);
        }
        D2D1_RECT_F ChipRect(float start, float width, float inset) const {
            auto rc = SpanRect(start, start + width);
            rc.top += inset;
            rc.bottom -= inset;
            return rc;
        }
        float ViewportLength() const {
            return vertical ? viewport.bottom - viewport.top : viewport.right - viewport.left;
        }
        float x0 = 0.0f;
        float y = 0.0f;
        float w = 0.0f;
        float h = 0.0f;
        float pitch = 0.0f;
        float end_x = 0.0f;
        float pinned_w = 0.0f;
        float scroll_max = 0.0f;
        float scroll_offset = 0.0f;
        D2D1_RECT_F viewport{}, scroll_left{}, scroll_right{}, new_button{};
        struct Slot { float extra; bool hidden; };
        std::vector<Slot> slots;
        std::vector<TabCloseAnimation::Item> items; // tabs, chips, then plus button
        struct Chip {
            float left = 0.0f;
            float width = 0.0f;
            int group = -1; // index into WindowViewModel::tab_groups
        };
        std::vector<Chip> chips;  // one chip at the start of each same-group run

        const TabCloseAnimation::Item* Tab(int index) const;
        const TabCloseAnimation::Item* ChipById(int group_id) const;
    };
    void SetVerticalTabs(const WindowViewModel& vm, float window_h);
    bool VerticalTabs() const { return vertical_tabs_height_ > 0; }
    D2D1_RECT_F VerticalTabsRect(float window_w) const;
    bool ContainsTabStripPoint(float window_w, float x, float y) const;
    TabStripMetrics ComputeTabStrip(const WindowViewModel& vm, float window_w) const;
    // Rest-slot rect of a title-bar tab (display index, no drag float).
    bool TabItemRect(const WindowViewModel& vm, float window_w, int index, D2D1_RECT_F* out) const;
    // Group chip rect (title-bar space); false when the group has no chip.
    bool TabGroupChipRect(const WindowViewModel& vm, float window_w, int group_index,
                          D2D1_RECT_F* out) const;
    bool ScrollTabStrip(const WindowViewModel& vm, float window_w, float steps);
    void ScrollDraggedTabs(float delta, uint64_t now);
    bool TickSurfaceScroll(uint64_t now);
    bool SurfaceScrollAnimating() const {
        return tab_strip_scroll_.animation.Pending() || details_scroll_x_.Pending() ||
            details_scroll_y_.Pending();
    }
    D2D1_RECT_F TabStripViewportRect(const WindowViewModel& vm, float window_w) const;
    bool TabIndicatorAnimating() const { return tab_indicator_.pending; }
    void CaptureTabCloseLayout(const WindowViewModel& vm, float window_w);
    bool TabCloseAnimating() const { return !tab_strip_scroll_.drag_started && tab_close_.Pending(); }
    bool SettingsSwitchAnimating() const { return settings_switch_animating_; }
    bool SurfaceAnimating() const { return surface_animating_; }
    float SettingsMaxScroll(const WindowViewModel& vm, float window_w, float window_h) const;
    std::vector<HitTestResult> SettingsControls(const WindowViewModel& vm, const D2D1_RECT_F& rect,
                                                bool include_offscreen = true) const;
    D2D1_RECT_F SettingsContentBounds(const WindowViewModel& vm, const D2D1_RECT_F& rect) const;
    bool SettingsContentTransitionPending() const { return settings_content_surface_.pending; }
    bool SettingsScrollbarGeometry(const WindowViewModel& vm, float window_w, float window_h,
                                   D2D1_RECT_F& track, D2D1_RECT_F& thumb, float& maximum) const;
    D2D1_RECT_F SettingsDropdownBounds(const WindowViewModel& vm, int index, float window_w, float window_h) const;
    float SettingsDestinationOffset(const WindowViewModel& vm, int setting_id, float window_w, float window_h) const;
    float SidebarMaxScroll(const WindowViewModel& vm, float window_w, float window_h) const;
    bool SidebarScrollbarGeometry(const WindowViewModel& vm, float window_w, float window_h,
                                  D2D1_RECT_F& track, D2D1_RECT_F& thumb, float& max_scroll) const;
    // How many deck cards the tray panel fits at the current sidebar width
    // without breaking the max-50%-overlap rule (>= 1).
    int TrayDeckCapacity(float window_w) const;

private:
    void ResetSurfaceTransitions();
    std::vector<int> toolbar_order_{186, 2, 3, 4, 6, 5, 7};
    struct TabStripScrollState {
        uint64_t drag_started = 0;
        float offset = 0.0f;
        SmoothScroll animation;
        float viewport_w = -1.0f;
        float content_w = -1.0f;
        float scale = 0.0f;
        int active = -1;
        size_t count = 0;
    };
    void DrawTitleBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawToolbar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawNavigationBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawCommandBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSidebar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawPane(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawPaneSlots(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawHome(const WindowViewModel& vm, const PaneViewModel& pane,
                  const D2D1_RECT_F& bounds, int pane_index, const Theme& theme);
    void DrawSettingsSwitch(const WindowViewModel& vm, const std::wstring& key, const D2D1_RECT_F& bounds,
                            fluent::ControlState state);
    void DrawDetailsPanel(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSinglePane(const WindowViewModel& vm, const PaneViewModel& pane,
                        const D2D1_RECT_F& bounds, int pane_index, bool focused, bool target,
                        const Theme& theme);
    DetailsColumnLayout DrawFileColumnHeader(const PaneViewModel& pane, const D2D1_RECT_F& bounds,
                                             const Theme& theme, std::wstring_view header_key,
                                             int pane_index, bool divider_active, bool resizing, int hover_divider);
    void DrawPaneEmptyState(const WindowViewModel& vm, const PaneViewModel& pane,
                            const D2D1_RECT_F& bounds, int pane_index, const Theme& theme);
    void DrawColumnStrip(const WindowViewModel& vm, const PaneViewModel& pane,
                         const D2D1_RECT_F& bounds, int pane_index, const Theme& theme);
    void DrawColumnStripColumn(const WindowViewModel& vm, const PaneViewModel& pane,
                               const ColumnStripColumnView& column, int column_id,
                               const D2D1_RECT_F& rc, int pane_index, const Theme& theme);
    void DrawPaneHeaderIcon(const D2D1_RECT_F& rc, PaneHeaderIcon icon, const D2D1_COLOR_F& color);
    bool HitTestColumnStrip(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds,
                            float x, float y, HitTestResult& out) const;
    void DrawStatusBar(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSettings(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSettingsButton(const WindowViewModel& vm, fluent::ButtonSpec spec);
    void DrawSettingsSegment(const WindowViewModel& vm, fluent::SegmentedItemSpec spec);
    void DrawSettingsContext(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSettingsPulseMenu(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSettingsSysCtx(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawCtxLayerCards(const D2D1_RECT_F& pulse, const D2D1_RECT_F& system,
                          bool system_current, bool other_hovered, const Theme& theme);
    IDWriteTextFormat* SysCtxTitleFormat();
    ComPtr<IDWriteTextFormat> sysctx_title_format_, sysctx_stat_format_;
    float sysctx_title_scale_ = 0;
    void DrawSettingsCore(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawSettingsHomeQuickAccess(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);

    void DrawList(const PaneViewModel& vm, float x, float y, float w, float h, const Theme& theme,
                  int hover_region = 0, int hover_control_index = -1, bool pane_focused = true,
                  const DetailsColumnLayout* columns = nullptr);
    void DrawListItems(const PaneViewModel& vm, float x, float y, float w, float h, const Theme& theme,
                       const DetailsColumnLayout& columns, int hover_region, int hover_control_index,
                       bool pane_focused, int hover_group = -1);
    void DrawScrollbar(const PaneViewModel& vm, float x, float y, float w, float h, const Theme& theme,
                       float hover = 0.0f);
    // Scatter deck of staged files inside the tray panel (draw + hit-test
    // share the geometry helpers in ui_renderer.cpp).
    void DrawTrayDeck(const WindowViewModel& vm, const D2D1_RECT_F& panel_rc,
                      const Theme& theme);

    void UpdateBrushes(const Theme& theme);
    void DrawButton(const D2D1_RECT_F& rc, const Theme& theme, const D2D1_COLOR_F& bg,
                    const std::wstring& glyph, const std::wstring& fallback,
                    const D2D1_COLOR_F& fg, bool round_right = false, bool round_left = false,
                    float size_factor = 1.0f);
    void DrawIconText(float x, float y, float w, float h, const std::wstring& glyph,
                      const std::wstring& fallback, const D2D1_COLOR_F& color, float size_factor = 1.0f);
    void DrawTextRect(ID2D1DeviceContext* dc, IDWriteTextFormat* format,
                      ID2D1SolidColorBrush* brush, std::wstring_view text,
                      float x, float y, float width, float height,
                      D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_CLIP,
                      bool native_text = false);
    void DrawFolderIcon(float x, float y, float size, const Theme& theme);
    void DrawFileIcon(float x, float y, float size, const Theme& theme);
    void DrawEntryIcon(const ListEntryView& entry, float x, float y, float size, const Theme& theme,
                       bool shell_icon_pending);
    bool DrawEmptyStateSvg(const D2D1_RECT_F& bounds, float opacity = 1.0f);
    bool EnsureEmptyStateSvg();
    bool DrawNoSelectionSvg(const D2D1_RECT_F& bounds, float opacity = 1.0f);
    bool EnsureNoSelectionSvg();
    bool DrawCuratedEmptyStateSvg(bool starred, const D2D1_RECT_F& bounds,
                                  float opacity = 1.0f);
    bool EnsureCuratedEmptyStateSvg(bool starred);
    bool DrawExcludeEmptySvg(const D2D1_RECT_F& bounds, float opacity = 1.0f);
    bool EnsureExcludeEmptySvg();
    bool EnsureFluentSvg(int resource_id, bool colorful = false);
    bool DrawFluentSvg(int resource_id, const D2D1_RECT_F& bounds, float opacity = 1.0f,
                       const D2D1_COLOR_F* foreground = nullptr, bool colorful = false);
    bool DrawTruncatedName(const std::wstring& name, float x, float y, float w, float h,
                           const Theme& theme, bool selected, const std::vector<NameMatchRange>& matches, bool dim_extension = false);
    bool DrawCenteredIconName(const std::wstring& name, const D2D1_RECT_F& bounds,
                              const D2D1_COLOR_F& color, const Theme& theme,
                              const std::vector<NameMatchRange>& matches);

    WindowMaterial material_;
    Compositor* compositor_ = nullptr;
    fluent::Painter painter_;
    std::unique_ptr<RenderCaches> owned_caches_;
    RenderCaches& caches_;
    ShellIconCache& icon_cache_ = caches_.icons;
    std::shared_ptr<ThumbnailCache> thumbnail_cache_owner_ = std::make_shared<ThumbnailCache>();
    ThumbnailCache& thumbnail_cache_ = *thumbnail_cache_owner_;
    PreviewHandlerHost preview_handler_;
    HWND notify_hwnd_ = nullptr;
    float scale_ = 1.0f;
    float title_bar_height_ = kTitleBarHeight;
    float toolbar_height_ = 88.0f;
    float status_height_ = 28.0f;
    float sidebar_width_ = 224.0f;
    float sidebar_width_dip_ = 224.0f;
    float pane_header_height_ = 40.0f;
    float column_header_height_ = 32.0f;
    float row_height_ = 34.0f;
    float row_height_dip_ = 34.0f;
    bool list_smart_date_ = true, list_zebra_ = true, list_size_bar_ = false;
    mutable ColumnAutoWidths auto_widths_{};
    mutable float auto_widths_scale_ = -1.0f;
    mutable std::wstring auto_widths_language_;
    mutable std::array<std::unordered_map<std::wstring, float>, 2> cell_text_widths_;
    mutable float cell_text_widths_scale_ = 0.0f;
    std::unordered_map<std::wstring, ComPtr<IDWriteTextLayout>> name_layout_cache_;
    std::deque<std::wstring> name_layout_order_;
    IDWriteTextFormat* name_layout_format_ = nullptr;
    std::array<uint32_t, 8> painted_columns_{};
    std::array<std::unordered_map<std::wstring, bool>, 8> painted_name_truncation_;
    size_t painted_name_pane_ = 0;
    // Staging tray card text: 13 px semibold name, 11 px folder line.
    mutable ComPtr<IDWriteTextFormat> tray_name_format_;
    mutable ComPtr<IDWriteTextFormat> tray_folder_format_;
    mutable float tray_formats_scale_ = 0.0f;
    float margin_ = 4.0f;
    float control_gap_ = 4.0f;
    D2D1_COLOR_F text_background_{};
    // Per-frame layer opacity (see ComputeLayerAlphas); 1 when opaque.
    float sheet_alpha_ = 1.0f;
    float card_alpha_ = 1.0f;
    bool details_visible_ = false;
    float details_width_ = 340.0f;
    bool terminal_visible_ = false;
    float terminal_width_ = kTerminalWidthDip;
    PreviewViewport details_viewport_;
    SmoothScroll details_scroll_x_;
    SmoothScroll details_scroll_y_;
    std::wstring details_preview_identity_;
    ContentRevealAnimation details_content_reveal_;
    bool details_content_animating_ = false;
    bool details_preview_ready_ = false;
    bool details_preview_dragging_ = false;
    bool details_preview_drag_pending_ = false;
    POINT details_preview_pointer_{};
    ULONGLONG details_zoom_label_until_ = 0;

    mutable ComPtr<ID2D1SolidColorBrush> brBg_;
    mutable ComPtr<ID2D1SolidColorBrush> brText_;
    mutable ComPtr<ID2D1SolidColorBrush> brTextSecondary_;
    mutable ComPtr<ID2D1SolidColorBrush> brTextDisabled_;
    mutable ComPtr<ID2D1SolidColorBrush> brFillHover_;
    mutable ComPtr<ID2D1SolidColorBrush> brFillPressed_;
    mutable ComPtr<ID2D1SolidColorBrush> brFillSelected_;
    mutable ComPtr<ID2D1SolidColorBrush> brFillInput_;
    mutable ComPtr<ID2D1SolidColorBrush> brStrokeCard_;
    mutable ComPtr<ID2D1SolidColorBrush> brStrokeDivider_;
    mutable ComPtr<ID2D1SolidColorBrush> brAccent_;
    mutable ComPtr<ID2D1SolidColorBrush> brAccentHover_;
    mutable ComPtr<ID2D1SolidColorBrush> brAccentText_;
    mutable ComPtr<ID2D1SolidColorBrush> brTagDot_;
    mutable ComPtr<ID2D1SolidColorBrush> brDanger_;
    mutable ComPtr<ID2D1SolidColorBrush> brDangerHover_;
    mutable ComPtr<ID2D1SolidColorBrush> brScrollbar_;
    mutable ComPtr<ID2D1SolidColorBrush> brIconFolder_;
    mutable ComPtr<ID2D1SolidColorBrush> brIconFile_;
    mutable ComPtr<ID2D1StrokeStyle> dashStroke_;
    ComPtr<ID2D1StrokeStyle> paneHeaderStroke_;
    mutable ComPtr<ID2D1SolidColorBrush> brFpsBg_;
    mutable ComPtr<ID2D1SolidColorBrush> brFpsText_;

    ComPtr<IDWriteTextFormat> preview_mono_format_;
    ComPtr<IDWriteTextLayout> details_text_layout_;
    std::wstring details_layout_text_;
    float details_layout_scale_ = 0;
    std::unordered_map<int, ComPtr<IDWriteTextFormat>> sized_icon_formats_;
    ComPtr<ID2D1DeviceContext5> empty_state_svg_dc_;
    ComPtr<ID2D1SvgDocument> empty_state_svg_;
    ComPtr<ID2D1SvgDocument> no_selection_svg_;
    ComPtr<ID2D1SvgDocument> recent_empty_svg_;
    ComPtr<ID2D1SvgDocument> starred_empty_svg_;
    ComPtr<ID2D1SvgDocument> exclude_empty_svg_;
    std::unordered_map<int, ComPtr<ID2D1SvgDocument>> fluent_svgs_;
    std::unordered_set<int> fluent_svg_failed_;
    mutable TabStripScrollState tab_strip_scroll_;
    float vertical_tabs_width_dip_ = 0;
    float vertical_tabs_height_ = 0;
    mutable TabCloseAnimation tab_close_;
    TabIndicatorAnimation tab_indicator_;
    float tab_indicator_scale_ = 0.0f;
    float tab_indicator_viewport_width_ = 0.0f;
    float tab_indicator_scroll_offset_ = 0.0f;
    float tab_indicator_window_width_ = 0.0f;
    bool motion_enabled_ = false;
    struct SettingsSwitchTrack {
        BinaryTransition transition;
        uint64_t frame = 0;
    };
    std::unordered_map<std::wstring, SettingsSwitchTrack> settings_switch_tracks_;
    uint64_t settings_switch_frame_ = 0;
    uint64_t settings_switch_now_ = 0;
    int settings_switch_page_ = -1;
    bool settings_switch_animating_ = false;
    SurfaceTransition page_surface_;
    SurfaceTransition address_path_surface_;
    SurfaceTransition pane_layout_surface_;
    const void* pane_layout_owner_ = nullptr;
    std::array<SurfaceTransition, 8> pane_surfaces_;
    std::array<SurfaceTransition, 8> pane_title_surfaces_;
    std::array<ItemReflowSurface, 8> item_reflow_surfaces_;
    struct ListHoverLayout {
        std::wstring context;
        D2D1_RECT_F viewport{};
        D2D1_POINT_2F scroll{};
    };
    std::array<ListHoverLayout, 8> list_hover_layouts_;
    std::array<ViewModeTransition, 8> view_mode_transitions_;
    struct PhotoViewCache;
    mutable std::array<std::shared_ptr<PhotoViewCache>, 8> photo_views_;
    std::wstring ViewModeTransitionIdentity(const PaneViewModel& vm) const;
    uint64_t ViewModeFrameSignature(const PaneViewModel& vm, const Theme& theme, bool focused,
                                    int hover_region, int hover_control_index, bool navigating = false) const;
    void RetainViewModeFrame(const PaneViewModel& vm, const ViewModeTransition& transition);
    int ViewModeIconFromPoint(const PaneViewModel& vm, D2D1_RECT_F viewport, float x, float y) const;
    bool item_reflow_dark_ = false;
    static std::wstring ItemReflowContext(const PaneViewModel& vm);
    const ItemReflowSurface* ItemReflowFor(const PaneViewModel& vm, D2D1_RECT_F viewport) const;
    SurfaceTransition settings_content_surface_;
    BinaryTransition details_open_motion_;
    BinaryTransition terminal_mode_motion_;
    BinaryTransition archive_toolbar_motion_;
    std::array<BinaryTransition, 5> details_section_motion_;
    bool UsesTerminalWidth() const {
        return terminal_visible_ || (!details_visible_ && terminal_mode_motion_.target > 0);
    }
    float RightPanelPreferredWidth() const;
    float details_motion_window_width_ = 0;
    ComPtr<ID2D1CommandList> details_exit_commands_;
    float details_exit_left_ = 0;
    float DetailsPanelTargetWidth(float window_width) const;
    DetailsHitRects DetailsLayout(const DetailsPanelView& details, const D2D1_RECT_F& panel) const;
    float SidePanelContentOpacity() const;
    void DrawSidePanelCard(const WindowViewModel& vm, const D2D1_RECT_F& panel, const Theme& theme);
    void DrawAnimatedDetailsPanel(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    void DrawTerminalPanel(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme);
    bool surface_animating_ = false;
    BinaryTransition tooltip_transition_;
    ComPtr<IDWriteTextLayout> tooltip_layout_;
    D2D1_RECT_F tooltip_area_{}, tooltip_bounds_{};
    std::wstring tooltip_text_;
    float tooltip_x_ = 0.0f;
    float tooltip_y_ = 0.0f;
    int tooltip_hover_region_ = 0;
    int tooltip_control_index_ = -1;
    int tooltip_sub_index_ = -1;
    void UpdateTooltipAnimation(const TooltipTarget& target, uint64_t now, bool animate);
    int painting_pane_ = 0;
    struct HoverTrack { BinaryTransition animation; uint64_t frame = 0; };
    std::unordered_map<std::wstring, HoverTrack> hover_tracks_;
    struct ControlHoverTrack {
        int pane;
        D2D1_RECT_F bounds;
        HoverTrack state;
        bool Matches(int index, const D2D1_RECT_F& rect) const noexcept {
            return pane == index && bounds.left == rect.left && bounds.top == rect.top &&
                bounds.right == rect.right && bounds.bottom == rect.bottom;
        }
    };
    std::vector<ControlHoverTrack> control_hover_tracks_;
    void PruneHoverTracks();
    float TickHover(HoverTrack& track, bool hovered, float enter_ms, float exit_ms);
    std::array<BinaryTransition, 14> settings_nav_tracks_{};
    float HoverOpacity(const std::wstring& key, bool hovered,
                       float enter_ms = BinaryTransition::kHoverEnterMs,
                       float exit_ms = BinaryTransition::kHoverExitMs);
    float ControlHoverOpacity(const D2D1_RECT_F& bounds, bool hovered);
    float SelectionOpacity(const std::wstring& key, bool selected);
    float MaintenanceProgress(const WindowViewModel& vm) const;
    float DisclosureProgress(const std::wstring& key, bool expanded);

};

} // namespace pulse::ui
