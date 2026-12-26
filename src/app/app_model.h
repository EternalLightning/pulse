// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_model.h — Split tree, Pane, Tab, staging tray models.
#pragma once
#include "../fs/fs_enum.h"
#include "../fs/git_status.h"
#include "../fs/fs_recycle.h"
#include "../fs/fs_snapshot.h"
#include "../fs/path_error.h"
#include "../model/details_columns.h"
#include "../model/display_aliases.h"
#include "../ui/binary_transition.h"
#include "../ui/row_tag_dots.h"
#include "../ui/sort_types.h"
#include "../ui/surface_motion.h"
#include "../ui/view_layout.h"
#include "places.h"
#include "column_view_model.h"
#include "entry_order_hold.h"
#include "pane_header_animation.h"
#include "file_group_state.h"
#include "banner_animation.h"
#include "network_connect.h"
#include "../index/content_result_store.h"
#include <map>
#include <atomic>
#include <memory>
#include <span>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <stack>
#include <optional>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <unordered_set>

namespace pulse { struct ContentSizeSummary; struct ContentSelectionRestore; }
namespace pulse::fs { struct PaneDifferences; }
namespace pulse::ui {
struct PaneViewModel;
struct RowPresentationCache;
struct SidebarGroup;
class TerminalSurface;
struct WindowViewModel;
}
namespace pulse::app {

// When navigating from a descendant to one of its ancestors, returns the
// immediate child of the destination that the user just left. Empty means the
// destination is not an ancestor (or either path is virtual).
std::wstring NavigationReturnChildName(const std::wstring& from_path,
                                       const std::wstring& destination_path);

enum class BannerType { None, Other, ContentIndex, SearchIncomplete, ContentScanRunning, Offline };

struct ArchiveListing;
struct PaneProjection;
struct GitStatusRefresh;
using SubmitViewProjection = std::function<bool(std::function<bool()>)>;

struct Tab {
    uint64_t network_identity = NextNetworkIdentity();
    struct NavigationViewport { float x = 0.0f; float y = 0.0f; };
    struct HistoryEntry {
        std::wstring path;
        // Older/path-only history has no search or viewport metadata.
        std::optional<std::wstring> search_origin;
        std::optional<NavigationViewport> viewport;
    };

    std::wstring current_path;
    ui::SurfaceMotion navigation_motion = ui::SurfaceMotion::Fade;
    uint64_t navigation_revision = 0;
    std::wstring archive_file, archive_prefix, archive_password;
    std::shared_ptr<std::atomic_bool> archive_cancel;
    std::shared_ptr<const ArchiveListing> archive_listing;
    std::unordered_set<std::wstring> archive_encrypted;
    std::stack<HistoryEntry> back_stack;
    std::stack<HistoryEntry> forward_stack;

    int selected_index = -1;
    int selection_anchor = -1;
    bool all_selected = false;
    std::unordered_set<int> selected;
    float scroll_y = 0.0f;
    float scroll_x = 0.0f;
    unsigned home_collapsed_mask = 0;
    std::array<ui::BinaryTransition, 3> home_group_transitions{};
    ui::ViewMode view_mode = ui::ViewMode::Details;
    bool pending_image_view = false;
    std::wstring flat_view_root;
    bool flat_refresh_pending = false;
    std::array<float, 5> flat_column_dividers{};
    bool FlatView() const { return !flat_view_root.empty(); }
    ui::ViewMode EffectiveViewMode() const { return FlatView() ? ui::ViewMode::Details : view_mode; }
    const std::wstring& ListingKey(const fs::DirEntry& entry) const { return FlatView() ? entry.full_path : entry.name; }
    bool view_mode_direct = false;
    uint64_t view_mode_revision = 0;
    uint64_t view_generation = 1;
    ui::SortColumn sort_column = ui::SortColumn::Name;
    ui::SortDirection sort_direction = ui::SortDirection::Asc;
    model::SecondarySort secondary_sort;
    ui::GroupMode group_mode = ui::GroupMode::Auto;
    mutable FileGroupState file_groups;
    ui::SortDirection group_direction = ui::SortDirection::Desc;
    bool downloads_auto_sort = false;
    ui::SortColumn sort_before_downloads = ui::SortColumn::Name;
    ui::SortDirection direction_before_downloads = ui::SortDirection::Asc;
    model::SecondarySort secondary_before_downloads;
    // Stored widths: Date, Type, Size, Cloud; search prepends Name.
    std::array<float, 4> details_column_dividers{};
    model::DetailsColumnPrefs details_columns;
    std::array<float, 5> search_column_dividers{};
    std::array<float, 5>& PathColumnDividers() { return FlatView() ? flat_column_dividers : search_column_dividers; }
    std::wstring filter_text;
    std::shared_ptr<const fs::PaneDifferences> comparison;
    bool differences_only = false;
    bool show_hidden_files = false;
    // Column (Miller) view toggle and user-dragged widths in DIP
    // (slot 0 = child column, slot k = k-th ancestor; see ColumnStripWidthDip).
    bool column_layout = false;
    std::vector<float> column_widths_dip;
    bool show_protected_os_files = false;
    std::wstring virtual_title; // tag/search views; empty for real folders
    std::wstring banner_title;
    std::wstring banner_message;
    BannerAnimation banner_animation;
    std::wstring network_search_root;
    std::wstring pending_network_pin;
    BannerType banner_type = BannerType::None;
    void SetBannerTitle(BannerType type, std::wstring title) {
        banner_type = type;
        banner_title = std::move(title);
    }
    void ClearBanner() {
        banner_type = BannerType::None;
        banner_title.clear();
        banner_message.clear();
    }
    bool net_readonly = false;
    uint64_t cache_unix = 0;
    int recent_filter = 0; // RecentFilter; transient per tab.
    int change_days = 7;
    uint32_t change_kind = UINT32_MAX;
    uint64_t change_cursor = 0;
    uint32_t change_request = 0;
    std::wstring change_empty_text, change_status_text;

    // Transient UI state.
    bool loading = false;
    bool listing_failed = false;
    DWORD listing_error_code = ERROR_SUCCESS;
    std::wstring listing_error_path;
    bool listing_probe_failure = false;
    void SetListingFailure(DWORD error, bool from_probe = false);
    void ClearListingFailure();
    fs::PathError ListingErrorKind() const;
    std::wstring ListingFailureDetails() const;
    uint64_t pending_generation = 0;
    uint64_t applied_generation = 0;
    // A replaced Tab resets this watermark even when its address is reused.
    uint64_t notify_patch_generation = 0;
    fs::SnapshotPtr snapshot;
    std::wstring snapshot_path;
    bool snapshot_provisional = false; // Visible cached listing awaiting a live enumeration.
    size_t directory_count = 0;
    size_t file_count = 0;
    std::wstring pending_selected_name;
    std::vector<std::wstring> pending_selected_names;
    bool pending_ensure_selection_visible = false;
    struct PendingLaunchedFile {
        std::wstring path;
        bool retry_missing = false;
        bool waiting_for_projection = false;
    } pending_launched_file;
    std::wstring pending_template_rename;
    std::wstring pending_created_name;
    std::vector<std::wstring> pending_created_names;
    std::vector<EntryRenameHint> held_renames;
    ColumnStripState column_strip; // listings shown beside the list in column view
    std::wstring git_root;
    std::shared_ptr<const fs::GitStatuses> git_statuses;
    std::shared_ptr<GitStatusRefresh> git_status_refresh;
    std::shared_ptr<std::vector<fs::DirEntry>> search_entries;
    std::shared_ptr<index::ContentResultStore> content_results;
    uint64_t content_revision = 0;
    bool content_count_final = false;
    DWORD content_scan_error = ERROR_SUCCESS;
    DWORD content_subscription_error = ERROR_SUCCESS;
    index::ContentSubscriptionFailure content_subscription_failure = index::ContentSubscriptionFailure::None;
    bool content_sort_override = false;
    uint64_t content_scanned_files = 0;
    uint64_t content_total_files = 0;
    std::shared_ptr<ContentSelectionRestore> content_selection_restore;
    uint64_t selection_revision = 0;
    std::shared_ptr<ContentSizeSummary> content_size_summary;
    // Cached aggregate of an immutable snapshot selection (see SelectionSizeSummary).
    struct SelectionSizeCache {
        uint64_t revision = UINT64_MAX;
        const void* snapshot = nullptr;
        size_t entry_count = 0;
        int selected_count = -1;
        uint64_t bytes = 0;
        int files = 0;
        int folders = 0;
        bool has_drive_root = false;
        bool parent_is_drive_root = false;
    };
    mutable SelectionSizeCache selection_size_cache;
    std::wstring content_filter;
    // Explicit bulk actions resolve off-page selections asynchronously. These
    // rows are pinned only for the duration of the action, not for browsing.
    std::map<size_t,index::ContentResultStore::Row> content_action_rows;
    bool content_action_ready = false;
    size_t content_action_count = 0;
    size_t EntryCount() const { if(content_action_ready && all_selected) return content_action_count; return content_results ? content_results->Count() : snapshot ? snapshot->size() : 0; }
    fs::DirEntry EntryAt(size_t index) const;
    size_t search_total = 0;
    size_t search_next_offset = 0;
    size_t pending_search_offset = 0;
    bool search_loading_more = false;
    bool search_awaiting_content = false;
    bool search_content_active = false;
    bool search_content_stopped = false;
    uint64_t search_index_revision = 0;
    uint64_t search_session_id = 0;
    uint64_t search_live_generation = 0;
    uint64_t filename_live_generation = 0;
    std::shared_ptr<std::vector<std::wstring>> search_snippets;
    std::wstring search_input_path;
    std::wstring search_input_text;
    std::wstring search_input_root;
    bool search_input_current = false;
    bool search_input_content = false;
    bool search_content_empty = false;
    bool search_relevance = true;
    bool search_allow_scan = false;
    std::wstring search_preserve_selection;
    // Focused content row identity, captured while row indices still match
    // content_revision; live deltas re-sort the store and are remapped by it.
    std::wstring content_focus_path;
    uint64_t content_focus_selection = UINT64_MAX;
    uint64_t content_focus_revision = UINT64_MAX;
    std::wstring search_origin_path;
    bool search_origin_valid = false;
    bool search_retaining_results = false;

    // Expensive snapshot-derived presentation data. These caches are mutable
    // because building a read-only view model must not turn an O(visible rows)
    // paint into an O(all search results) operation on every frame.
    mutable fs::SnapshotPtr view_cache_snapshot;
    mutable const PlacesCatalog* view_cache_places = nullptr;
    mutable uint64_t view_cache_places_revision = 0;
    mutable model::DisplayAliasSnapshot view_cache_display_aliases;
    mutable std::shared_ptr<const PaneProjection> view_projection;
    mutable std::shared_ptr<PaneProjection> pending_view_projection;
    std::optional<std::pair<uint64_t, float>> projection_reveal_selection;
    mutable std::shared_ptr<const ui::RowTagDots> view_tag_dots;
    mutable std::shared_ptr<ui::RowPresentationCache> view_row_cache;

    void ClearSelection();
    void PruneFileGroupSelection();
    bool WaitingForFileGroupProjection() const;
    bool EntryVisible(int index) const;
    // A hidden entry needs "show hidden"; an entry that is hidden *and* system is
    // also a protected operating system file and needs its own option, the way
    // File Explorer gates desktop.ini and friends behind a second checkbox.
    bool AllowsAttributes(DWORD attrs) const;
    bool ShowsEveryEntry() const { return show_hidden_files && show_protected_os_files && !differences_only; }
    void SetShowHiddenFiles(bool show);
    void SetShowProtectedOsFiles(bool show);
    int CountBound() const;
    void MaterializeSelection();
    void SelectOnly(int index);
    void ToggleSelect(int index);
    void SelectRange(int from, int to);
    void SelectAll();
    void SelectIndices(const std::vector<int>& indices);
    void InvertIndices(const std::vector<int>& universe);
    void MoveFocus(int index, bool extend);
    bool IsSelected(int index) const;
    int SelectedCount() const;
    std::vector<int> SelectedIndices() const;
    // Sum of selected file sizes (folders counted, not sized). Cached per
    // selection revision + snapshot so the status bar stays O(1) per paint.
    // Not for content_results tabs (use ContentSelectionSize).
    void SelectionSizeSummary(uint64_t* bytes, int* files, int* folders) const;
    bool SnapshotSelectionHasDriveRoot() const;
    void RemapSelection(const std::vector<std::wstring>& names, const std::wstring& focus_name);

    // Navigation helpers.
    void ClearArchiveView();
    // Returns false when already at the destination, preserving the view and history.
    bool NavigateTo(const std::wstring& path, ui::SurfaceMotion motion = ui::SurfaceMotion::Fade);
    bool CanGoBack() const { return !back_stack.empty(); }
    bool CanGoForward() const { return !forward_stack.empty(); }
    std::wstring GoBack();
    std::wstring GoForward();
    std::wstring GoUp();
    void SetSnapshot(fs::SnapshotPtr value);
    void HoldEntryRename(const std::wstring& old_name, const std::wstring& new_name);
    void PrepareEntryRefresh(bool explicit_refresh);
    void ClearEntryRenameHints();
    // Consumes a background projection; only follows and prunes selection rename hints.
    fs::SnapshotPtr PrepareEntrySnapshot(fs::SnapshotPtr fresh,
                                        std::vector<std::wstring>& selected_names,
                                        std::wstring& focus_name);

    std::optional<NavigationViewport> pending_history_viewport;
};

bool NameMatchesPattern(std::wstring_view name, std::wstring_view needle);
void CollectFilterMatches(const Tab& tab, const PlacesCatalog* places, std::vector<int>& out);
index::ContentResultStore::Filter ContentFilter(const std::wstring& text, const PlacesCatalog& places);

// A browser-style tab group: named, colored; window tabs join via LayoutTab::tab_group.
struct TabGroup {
    int id = 0;
    std::wstring name;
    uint32_t color_rgb = 0;
    bool collapsed = false; // header shows only the chip; member tabs hide
};

// Move a contiguous run of len items at pos one slot left (dir<0) or right
// (dir>0). Returns the new run position (unchanged when out of range).
int MoveTabRun(std::vector<int>& order, int pos, int len, int dir);

// Collapsed-group chip drag geometry, in px: chips are px-positioned on the
// strip, unlike tabs which animate in slot units.

// Visual width of a collapsed group's drag block: the chip plus the gap the
// strip layout reserves after every chip.
float CollapsedChipBlockW(float chip_w, float chip_gap);

// True when the floating block ([block_left, block_left+block_w) px) has
// crossed the neighbor's (animated) center while moving in dir (<0 left,
// >0 right). Mirrors the expanded-run crossing rule.
bool ChipBlockCrossed(float block_left, float block_w, float neighbor_center, int dir);

// Track start (px) for a strip unit displaced by a block move: it currently
// sits at old_rest + cur_off and must land at new_rest.
float DisplacedRestDelta(float old_rest, float cur_off, float new_rest);

// Contiguous run [pos, pos+len) of group gid's members in a strip order
// (display position -> tab index; tab_group_of maps tab index -> group id)
// that contains display position at. {0,0} when at is out of range or the
// tab there is not in gid. Single tabs hop a whole group by MoveTabRun on
// this run, so a dragged tab can never land inside a group.
struct GroupRun { int pos = 0; int len = 0; };
GroupRun FindGroupRun(const std::vector<int>& order,
                      const std::vector<int>& tab_group_of,
                      int at, int gid);
bool MoveTabGroupAcrossFreeTab(std::vector<int>& order,
                               const std::vector<int>& tab_group_of,
                               int member_pos, int dir);

struct Pane {
    std::shared_ptr<void> lifetime_token = std::make_shared<int>(0);
    Tab view;
    bool focused = false;
    bool target = false;
    float filter_expand = 0.0f;
    PaneHeaderAnimation header_animation;
    float filter_animation_from = 0.0f;
    float filter_animation_target = 0.0f;
    uint64_t filter_animation_start = 0;

    ~Pane();

    Tab* ActiveTab() { return &view; }
    const Tab* ActiveTab() const { return &view; }

    // Only list settings follow a split. Column-view navigation belongs to this pane.
    void NewTab(const std::wstring& path, const Tab* list_source = nullptr);
};

enum class SplitOrientation { Horizontal, Vertical };

// Vertical = left | right (vertical divider). Horizontal = top / bottom.
enum class LayoutPreset : int {
    Single = 0,
    TwoVertical = 1,
    TwoHorizontal = 2,
    Three = 3,
    FourGrid = 4,
};

struct SplitContainer {
    bool is_leaf = true;
    SplitOrientation orientation = SplitOrientation::Horizontal;
    float ratio = 0.5f;
    std::unique_ptr<SplitContainer> first;
    std::unique_ptr<SplitContainer> second;
    Pane* pane = nullptr;

    static std::unique_ptr<SplitContainer> CreateLeaf(Pane* pane);
    static std::unique_ptr<SplitContainer> Join(SplitOrientation orient, float ratio,
                                                std::unique_ptr<SplitContainer> first,
                                                std::unique_ptr<SplitContainer> second);
    template<typename Fn>
    void ForEachPane(Fn&& visit) const {
        if (is_leaf) {
            if (pane) visit(*pane);
            return;
        }
        if (first) first->ForEachPane(visit);
        if (second) second->ForEachPane(visit);
    }
    void CollectPanes(std::vector<Pane*>& out) const;
};

struct SplitterLayout {
    SplitContainer* node = nullptr;
    D2D1_RECT_F hit_rect{};
    D2D1_RECT_F parent_bounds{};
    SplitOrientation orientation = SplitOrientation::Vertical;
};

size_t LayoutPresetCount(LayoutPreset preset);
std::unique_ptr<SplitContainer> MakePresetTree(LayoutPreset preset,
                                               const std::vector<Pane*>& panes);
void LayoutSplitTree(const SplitContainer& root, const D2D1_RECT_F& bounds, float gap,
                     std::vector<std::pair<Pane*, D2D1_RECT_F>>& out,
                     std::vector<SplitterLayout>* splitters = nullptr);
float ClampSplitRatio(float ratio, const D2D1_RECT_F& bounds, SplitOrientation orientation,
                      float gap);
void ApplySplitRatio(SplitContainer& node, const D2D1_RECT_F& parent_bounds, float gap,
                     float pointer_x, float pointer_y);
void CollectSplitRatios(const SplitContainer& node, std::vector<float>& out);
void ApplySplitRatios(SplitContainer& node, const std::vector<float>& ratios);
void FillPaneViewModel(ui::PaneViewModel& out, const Pane& pane,
                       const PlacesCatalog* places = nullptr,
                       const SubmitViewProjection& submit = {});
bool PaneProjectionReady(const Tab& tab);
void SyncPaneProjection(const Tab& tab, const PlacesCatalog* places,
                        const SubmitViewProjection& submit, bool publish);

// One window tab = one working layout (pane count, split ratios, each column).
struct LayoutTab {
    std::wstring title; // empty = derive from the focused folder
    uint32_t marker_rgb = 0;
    bool pinned = false;
    bool marker_from_pin = false;
    int tab_group = 0;
    LayoutPreset layout = LayoutPreset::Single;
    std::vector<std::unique_ptr<Pane>> panes;
    std::unique_ptr<SplitContainer> root;
    int focused_index = 0;
    int target_index = -1;
    std::shared_ptr<ui::TerminalSurface> terminal;
    bool terminal_open = false;

    void SetMarker(uint32_t color) {
        marker_rgb = color;
        marker_from_pin = false;
    }
    void SetPinned(bool pin, uint32_t automatic_color) {
        pinned = pin;
        if (pin && !marker_rgb) {
            marker_rgb = automatic_color;
            marker_from_pin = true;
        } else if (!pin && marker_from_pin) SetMarker(0);
    }

    Pane* FocusedPane();
    const Pane* FocusedPane() const;
    Tab* ActiveFolder();
    const Tab* ActiveFolder() const;
};

struct WindowTabs {
    std::vector<std::unique_ptr<LayoutTab>> items;
    size_t active = 0;
    std::vector<TabGroup> tab_groups;
    int next_tab_group_id = 1;
    std::function<void(LayoutTab&)> before_close;
    std::function<bool(const LayoutTab&)> confirm_close;

    LayoutTab* Active() { return active < items.size() ? items[active].get() : nullptr; }
    const LayoutTab* Active() const { return active < items.size() ? items[active].get() : nullptr; }
    std::vector<Pane*> VisiblePanes() const;

    void EnsureDefault();
    // An empty path opens This PC; callers choose any default folder explicitly.
    LayoutTab& NewTab(const std::wstring& path);
    LayoutTab& NewTabAt(size_t index, const std::wstring& path);
    bool CloseTab(size_t idx, bool confirm = true);
    void SwitchTab(size_t idx);
    void MoveTab(size_t from, size_t to);
};

std::unique_ptr<LayoutTab> MakeSingleLayoutTab(const std::wstring& path,
                                               const Tab* source = nullptr);
std::vector<Pane*> RebuildLayoutRoot(LayoutTab& tab);
std::wstring LayoutTabTitle(const LayoutTab& tab);
std::wstring TabTitle(const std::wstring& path);
void FillWindowTabStrip(ui::WindowViewModel& vm, const WindowTabs& tabs,
                        std::span<const int> order = {});

// Pull every group's members into one contiguous run (group order by first
// appearance; member order preserved). Chromium keeps groups always
// contiguous (TabGroup::ListTabs contract); call after membership changes
// that can split a run. Remaps WindowTabs::active by pointer identity.
void NormalizeGroupRuns(WindowTabs& tabs);

// Published panes keep their own immutable snapshot across clipboard changes.
class CutSelection {
public:
    using Names = std::unordered_set<std::wstring>;
    void Set(const std::vector<std::wstring>& paths);
    void Clear() { folders_.clear(); }
    std::shared_ptr<const Names> InFolder(const std::wstring& folder) const;

private:
    std::unordered_map<std::wstring, std::shared_ptr<Names>> folders_;
};

// ---------------------------------------------------------------------------
// Staging tray: collect file paths into batches.
// ---------------------------------------------------------------------------
enum class TrayMetadataState { Pending, Resolving, Ready, Missing, Unavailable };
struct TrayMetadataTicket {};

struct TrayMetadataRequest {
    std::wstring path;
    std::weak_ptr<const TrayMetadataTicket> ticket;
};

struct TrayMetadataResult {
    TrayMetadataRequest request;
    TrayMetadataState state = TrayMetadataState::Unavailable;
    DWORD attrs = 0;
    uint64_t size = 0;
};

struct TrayItem {
    std::wstring path;
    // Pending/unavailable facts keep the intent eligible for ops validation.
    bool exists = true;
    bool is_dir = false;
    DWORD attrs = 0;
    uint64_t size = 0;
    TrayMetadataState metadata_state = TrayMetadataState::Pending;
    std::shared_ptr<const TrayMetadataTicket> metadata_ticket = std::make_shared<TrayMetadataTicket>();
};

struct TrayBatch {
    std::vector<TrayItem> items;
    bool move_intent = false;
    uint64_t total_size = 0;
};

class StagingTray {
public:
    StagingTray() = default;
    StagingTray(const StagingTray& other);
    StagingTray& operator=(const StagingTray& other);
    StagingTray(StagingTray&& other);
    StagingTray& operator=(StagingTray&& other);
    const std::vector<TrayBatch>& batches() const { return batches_; }
    uint64_t AvailabilityRevision() const { return availability_revision_; }

    // Collect selected full paths. move_intent = true for Ctrl+X.
    void Collect(const std::vector<std::wstring>& paths, bool move_intent);
    void RemoveBatch(size_t idx);
    void RemoveItem(size_t batch_idx, size_t item_idx);
    void RemoveDeleted(const std::vector<std::wstring>& paths);
    void Clear();

    std::vector<TrayMetadataRequest> BeginMetadataQueries(size_t limit = 256);
    void RetryMetadataQueries(const std::vector<TrayMetadataRequest>& requests);
    bool ApplyMetadataResults(const std::vector<TrayMetadataResult>& results);

    // For serialization.
    void ToJson(std::wstring& out) const;
    bool FromJson(const std::wstring& in);

private:
    void ResetMetadataTickets();
    std::vector<TrayBatch> batches_;
    uint64_t availability_revision_ = 0;
    bool metadata_queries_exhausted_ = true;
};

// ---------------------------------------------------------------------------
// Sidebar data (quick access + drives).
// ---------------------------------------------------------------------------
struct SidebarEntry {
    std::wstring label;
    std::wstring detail;
    std::wstring glyph;
    std::wstring fallback;
    std::wstring badge;
    uint32_t badge_rgb = 0x0078D4;
    D2D1_COLOR_F color = {};
    D2D1_COLOR_F tag_dot = {};
    bool danger = false;
    bool is_tag = false;
    bool show_count = false;
    int count = 0;
    std::wstring path;
    bool is_drive = false;
    bool drive_without_media = false;
    float used_ratio = 0.0f;
    bool expandable = false;
    // Built-in quick-access link (BuiltinQuickAccess), -1 for user entries.
    // The quick-access menu toggles these one by one.
    int builtin = -1;
    std::wstring icon_path; // optional Shell icon source, independent of navigation
};

struct CloudRoot;
SidebarEntry BuildCloudSidebarEntry(const CloudRoot& root);

// Built-in quick-access links, in the order they are listed. The stored mask
// (session "quickAccessHidden") is indexed by these values, so changing the set
// or the order needs a session migration (see kSessionVersion in session.cpp).
enum class BuiltinQuickAccess : int {
    Recent = 0,
    Desktop,
    Downloads,
    RecycleBin,
    Count,
};

// Sidebar sections. The ids are stable: the collapse/hide bitmasks stored in the
// session are indexed by them, and the user may reorder the groups by dragging.
enum class SidebarSectionId : int {
    Workspaces = 0,
    QuickAccess,
    SavedSearches,
    Drives,
    Tags,
    Networks,
    Cloud,   // OneDrive accounts; leads the pane, the way Explorer shows them.
    Starred, // Starred items: a section of their own, next to quick access.
    Count,
};

inline constexpr int kSidebarSectionCount = static_cast<int>(SidebarSectionId::Count);

// Retired section ids stay reserved for session masks and saved display orders.
constexpr bool IsSidebarSectionAvailable(SidebarSectionId id) {
    return id != SidebarSectionId::SavedSearches;
}

// Sections whose rows are the section itself: they render without a header and
// cannot be folded as a whole. Single source of truth — the view-model builder
// and the section menu both ask here.
constexpr bool IsHeaderlessSection(SidebarSectionId id) {
    return id == SidebarSectionId::Starred || id == SidebarSectionId::Cloud;
}

// Display order used until the user drags a section header to a new position.
std::vector<int> DefaultSidebarOrder();

// Index of a section inside WindowViewModel::sidebar, or -1 when the model does
// not carry it. Lets callers address sections by id instead of open-coding a
// find_if over the group list.
int SidebarSectionIndex(const ui::WindowViewModel& vm, int section_id);

struct SidebarModel {
    std::vector<SidebarEntry> quick_access;
    std::vector<SidebarEntry> saved_searches;
    std::vector<SidebarEntry> drives;
    std::vector<SidebarEntry> cloud;   // OneDrive accounts (empty while signed out)
    std::vector<SidebarEntry> starred; // the "starred items" root row
    std::vector<SidebarEntry> system_networks;
};

SidebarModel BuildSidebarModel(const fs::RecycleBinInfo* recycle = nullptr);
std::vector<SidebarEntry> BuildQuickAccessDefaults(const fs::RecycleBinInfo* recycle = nullptr);
ui::SidebarGroup BuildQuickAccessGroup(const std::vector<SidebarEntry>& defaults, const model::PlacesCatalog* places,
                                       uint32_t hidden_mask, const std::wstring& git_root = {});
std::vector<SidebarEntry> BuildOneDriveEntries();

// ---------------------------------------------------------------------------
// View-model builders.
// ---------------------------------------------------------------------------
std::wstring FindGitRoot(const std::wstring& path);
ui::WindowViewModel BuildWindowViewModel(const Pane& pane,
                                         const SidebarModel& sidebar, bool focused, bool maximized, bool dark,
                                         const PlacesCatalog* places = nullptr,
                                         uint32_t sidebar_collapsed_mask = 0,
                                         uint32_t sidebar_hidden_mask = 0,
                                         bool starred_expanded = true,
                                         const std::vector<int>* sidebar_order = nullptr,
                                         uint32_t quick_access_hidden_mask = 0,
                                         bool include_status = true,
                                         const SubmitViewProjection& submit = {});

// Sanitizes a stored section order: keeps only known ids, appends the missing
// ones, drops duplicates. Returns DefaultSidebarOrder() when nothing survives.
std::vector<int> NormalizeSidebarOrder(const std::vector<int>& order);

} // namespace pulse::app
