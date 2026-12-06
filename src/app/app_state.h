// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_state.h — Window process state, shot request, and WM_APP message ids.
#pragma once

#include "../common/path_utils.h"
#include "../ui/ui_compositor.h"
#include "../ui/smooth_scroll.h"
#include "../ui/notification_toast.h"
#include "../ui/ui_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/operation_center.h"
#include "../ui/quick_preview_window.h"
#include "../fs/fs_enum.h"
#include "../fs/fs_recycle.h"
#include "../fs/fs_snapshot.h"
#include "../fs/fs_watch.h"
#include "app_model.h"
#include "device_navigation.h"
#include "app_core.h"
#include "sidebar_scrollbar_fade.h"
#include "sidebar_project_animation.h"
#include "ui_schedule_state.h"
#include "home_catalog.h"
#include "app_network_access.h"
#include "app_network_locations.h"
#include <deque>
#include "content_results_ui.h"
#include "app_worker.h"
#include "app_notify_patch.h"
#include "tray_metadata.h"
#include "../common/window_result_mailbox.h"
#include "cloud_commands.h"
#include "git_status_ui.h"
#include "cloud_download.h"
#include "app_drop_shortcuts.h"
#include "window_size_lock.h"
#include "external_open.h"
#include "clipboard_availability.h"
#include "clipboard_paste_choice.h"
#include "tag_discovery_cache.h"
#include "places.h"
#include "details_meta.h"
#include "details_attribute_toggle.h"
#include "folder_sizes.h"
#include "context_menu_prefs.h"
#include "context_menu_controller.h"
#include "shell_verbs.h"
#include "app_prefs.h"
#include "text_compare_selection.h"
#include "../ui/text_diff_window.h"
#include "system_integration.h"
#include "saved_search.h"
#include "search_history.h"
#include "settings_controller.h"
#include "settings_input.h"
#include "single_instance_coordinator.h"
#include "tray_controller.h"
#include "global_search_hotkey.h"
#include "global_search_window.h"
#include "tab_controller.h"
#include "session.h"
#include "duplicate_scan.h"
#include "../index/index_client.h"
#include "app_change_tracking.h"
#include "unc_probe_scheduler.h"
#include "../index/network_agent_client.h"
#include "../index/content_search_client.h"
#include "display_alias_search.h"
#include "../ops/ops_manager.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pulse {
struct FolderSizesUiCache;
struct PaneToolsState;

constexpr UINT WM_WORKER_RESULT = WM_APP + 1;
constexpr UINT WM_OPS_NOTIFY = WM_APP + 2;
constexpr UINT WM_INDEX_NOTIFY = WM_APP + 40;
constexpr UINT WM_INDEX_SEARCH = WM_APP + 42;
constexpr UINT WM_NET_PROBE = WM_APP + 41;
constexpr UINT WM_TAG_ADS_WARNING = WM_APP + 43;
constexpr UINT WM_TAG_ADS_DISCOVERED = WM_APP + 44;
// Explorer context-menu integration (优化.md §7).
constexpr UINT WM_SHELLCTX_ITEMS = WM_APP + 45;  // ShellCtxItemsPayload*
constexpr UINT WM_SHELL_VERBS = WM_APP + 46;     // WindowResultMailbox notification
constexpr UINT WM_DETAILS_META = WM_APP + 47;    // DetailsMetaResult*
constexpr UINT WM_SETTINGS_TASK_RESULT = WM_APP + 48;
constexpr UINT WM_SHELL_CACHE_INVALIDATE = WM_APP + 49;
constexpr UINT WM_NETWORK_INDEX_NOTIFY = WM_APP + 51;
constexpr UINT WM_NETWORK_INDEX_SEARCH = WM_APP + 52;
constexpr UINT WM_CONTENT_SEARCH = WM_APP + 53;
constexpr UINT WM_CONTENT_SELECTION = WM_APP + 64;
constexpr UINT WM_DUPLICATE_SCAN = WM_APP + 58;
constexpr UINT WM_QUICK_PREVIEW_NAVIGATE = WM_APP + 54;
constexpr UINT WM_QUICK_PREVIEW_OPEN = WM_APP + 55;
constexpr UINT WM_QUICK_PREVIEW_COMMAND = WM_APP + 65;  // wParam ui::QuickPreviewAction, lParam bit0 = Shift
constexpr UINT WM_RECYCLE_INFO = WM_APP + 57;
constexpr UINT WM_DUP_VOLUMES = WM_APP + 59;     // WindowResultMailbox notification
constexpr UINT WM_SEARCH_HISTORY = WM_APP + 62;
constexpr UINT WM_CHANGE_TRACKING = WM_APP + 63;
constexpr UINT WM_EXIT_READY = WM_APP + 67;
constexpr UINT WM_HEADER_DROP_RESULT = WM_APP + 71;
constexpr UINT WM_CLIPBOARD_PASTE_RESULT = WM_APP + 72;
constexpr UINT WM_EXTERNAL_OPEN_READY = WM_APP + 73;
constexpr UINT WM_NEW_WINDOW = WM_APP + 76; // heap resolved target for the new window
constexpr UINT WM_DETACH_LAYOUT_TAB = WM_APP + 77;
constexpr UINT WM_DETACH_PANE = WM_APP + 78;
constexpr UINT WM_CLOUD_DOWNLOAD = WM_APP + 110;
constexpr UINT WM_CLOUD_PIN_DONE = WM_APP + 111;
constexpr UINT WM_DROP_SHORTCUTS_RESULT = WM_APP + 79;
constexpr UINT WM_DETAILS_ATTRIBUTE_RESULT = WM_APP + 80;
constexpr UINT WM_UI_KICK = WM_APP + 106;
constexpr UINT kTimerUi = 1;
constexpr UINT kTimerUiDeadline = 2;
constexpr UINT kTimerDeferredStartup = 3;

enum class OmnibarMode { Path, Mixed, Command, Project };

struct TrayDeckEntry {
    int batch = -1;
    int sub = -1;
    const app::TrayItem* item = nullptr;
};

struct TagAdsDiscovery {
    std::wstring path;
    uint64_t version = 0;
    bool readable = false;
    std::vector<app::TagAdsRecord> records;
    std::vector<std::wstring> legacy_names;
};

struct ShotRequest {
    bool active = false;
    std::wstring path;
    std::wstring output;
    bool force_dark = false;
    int width = 0;
    int height = 0;
    ui::ViewMode view_mode = ui::ViewMode::Details;
    bool sort_date = false;
    std::wstring language;
    std::chrono::steady_clock::time_point start;
};

struct Timing {
    double first_frame_ms = 0.0;
    double sort_done_ms = 0.0;
    double enum_ms = 0.0;
    double sort_ms = 0.0;
    // Frame breakdown used by the performance overlay.  Draw includes the
    // UI model build and D2D EndDraw; present includes swap-chain pacing.
    double draw_ms = 0.0;
    double present_ms = 0.0;
    bool first_frame_recorded = false;
};

struct HeaderDropResult {
    app::Pane* pane = nullptr;
    int pane_slot = -1;
    std::weak_ptr<void> pane_lifetime;
    uint64_t view_generation = 0;
    std::wstring pane_path;
    std::wstring folder;
    std::vector<std::wstring> sources;
    DWORD accepted_effect = DROPEFFECT_NONE;
    DWORD fallback_effect = DROPEFFECT_NONE;
};

struct HeaderDropQueryState {
    std::mutex mutex;
    uint64_t generation = 0;
    std::optional<HeaderDropResult> result;
    uint64_t hint_generation = 0;
    std::vector<std::wstring> hint_sources;
    std::wstring folder_hint;
    bool hint_ready = false;
};

struct ShellVerbsResult {
    std::wstring ext;
    std::vector<app::StaticVerb> verbs;
};

struct AppState : AppCoreOwner {
    AppState()
        : AppCoreOwner(std::make_unique<AppCore>()), core(*owned_core),
          renderer(core.render_caches), tray(core.tray), places(core.places),
          ctxMenuPrefs(core.context_menu_prefs), appPrefs(core.app_prefs),
          searchHistory(core.search_history), searchHistoryWriter(core.search_history_writer),
          single_instance(core.single_instance), savedSearches(core.saved_searches) {}
    explicit AppState(AppCore& shared)
        : AppCoreOwner(), core(shared), renderer(core.render_caches),
          tray(core.tray), places(core.places), ctxMenuPrefs(core.context_menu_prefs),
          appPrefs(core.app_prefs), searchHistory(core.search_history),
          searchHistoryWriter(core.search_history_writer), single_instance(core.single_instance),
          savedSearches(core.saved_searches) {}
    AppState(const AppState&) = delete;
    AppState& operator=(const AppState&) = delete;

    AppCore& core;
    bool secondary_window = false;
    bool exit_confirming = false;
    bool exit_requested = false;
    std::atomic<bool> exit_stop_finished{false};
    std::thread exit_thread;
    // Active extractions may keep pumping messages after their progress is hidden.
    struct ArchiveOperation {
        std::shared_ptr<std::atomic_bool> done;
        std::shared_ptr<std::atomic_bool> cancel;
    };
    std::vector<ArchiveOperation> archive_operations;
    HWND hwnd = nullptr;
    app::CloudDownloads cloud_downloads;
    std::optional<app::CloudPreviewIntent> cloud_preview_intent;
    std::shared_ptr<std::atomic<bool>> cloud_pin_cancel;
    std::shared_ptr<WindowResultMailbox<app::CloudPinCompletion>> cloud_pin_mailbox;
    uint64_t cloud_roots_revision = 0;
    uint64_t cloud_sync_revision = 0;
    ULONGLONG cloud_status_tick = 0;
    ipc::ShellClient::Owner device_shell_owner;
    std::shared_ptr<WindowResultMailbox<app::DeviceOperationResult>> device_operation_mailbox;
    std::shared_ptr<WindowResultMailbox<ShellVerbsResult>> shell_verbs_mailbox;
    std::shared_ptr<WindowResultMailbox<bool>> shell_registry_mailbox;
    std::shared_ptr<WindowResultMailbox<app::ClipboardPasteResult>> clipboard_paste_mailbox;
    std::shared_ptr<WindowResultMailbox<app::ShortcutDropResult>> shortcut_drop_mailbox;
    std::shared_ptr<WindowResultMailbox<app::ExternalOpenResult>> external_open_mailbox;
    std::shared_ptr<WindowResultMailbox<app::DetailsAttributeResult>> details_attribute_mailbox;
    std::unordered_map<std::wstring, size_t> details_attribute_pending;
    uint64_t external_open_issued_sequence = 0;
    std::shared_ptr<WindowResultMailbox<std::vector<index::VolumeInfo>>> dup_volumes_mailbox;
    app::UiScheduleState ui_schedule;
    unsigned deferred_startup_step = 0;
    bool first_frame_drawn = false;
    ui::Compositor compositor;
    ui::NotificationToast notification_toast;
    ui::MainRenderer renderer;
    ui::QuickPreviewWindow quickPreview;
    app::TextCompareSelection text_compare_selection;
    std::unique_ptr<ui::TextDiffWindow> text_diff;
    // View row the quick preview was anchored to when Delete ran from inside
    // it; SyncQuickPreview re-anchors there once the listing drops the entry
    // so the preview steps to the neighbouring file instead of closing.
    int quickPreviewAnchorView = -1;
    struct PreviewDeleteIntent {
        uint64_t task_id = 0;
        app::Tab* tab = nullptr; // compared only while validating the active tab
        uint64_t view_generation = 0;
        std::wstring tab_path;
        std::wstring shown_path;
        int view_row = -1;
        bool succeeded = false;
    };
    std::optional<PreviewDeleteIntent> previewDeleteIntent;

    app::WindowTabs window_tabs;
    std::shared_ptr<PaneToolsState> pane_tools;
    app::Pane* pane = nullptr;          // focused leaf of the current layout tab
    app::Pane* targetPane = nullptr;    // Ctrl+D marked destination
    std::shared_ptr<HeaderDropQueryState> header_drop_query = std::make_shared<HeaderDropQueryState>();

    fs::SnapshotStore store;
    struct ExplicitEntryRefresh {
        std::wstring path;
        uint64_t generation = 0;
    };
    // UI-only request intent; dirty/watch retries may not downgrade F5/sort.
    std::map<app::Tab*, ExplicitEntryRefresh> explicit_entry_refreshes;
    app::WorkerPool worker;
    app::ClipboardAvailability clipboard_availability;
    fs::DirWatchSet watches;
    fs::DirWatchSet flat_watches;
    std::unordered_map<std::wstring, std::unique_ptr<app::GitStatusWatch>> git_status_watches;
    struct DirNotifyBatch {
        std::wstring path;
        bool overflow = false;
        std::vector<fs::DirNotifyEvent> events;
        bool flat = false;
    };
    std::mutex notify_mu;
    std::vector<DirNotifyBatch> notify_queue;
    app::NotifyPatchState notify_patches;
    struct CoalescedSizePatch {
        std::wstring path;
        std::wstring name;
        ULONGLONG due = 0;
    };
    std::vector<CoalescedSizePatch> size_patches;
    ULONGLONG last_unc_poll = 0;

    app::SidebarModel sidebar;
    app::HomeCatalog home_catalog;
    std::shared_ptr<app::NetworkAccessState> network_access;
    std::shared_ptr<NetworkLocationLoad> network_locations;
    fs::RecycleBinInfo recycle_info;
    uint64_t recycle_listing_generation = 0;
    // SHQueryRecycleBin and $I files lag IFileOperation; retry occupancy/list
    // after recycle mutations and ignore occupancy that still matches the
    // pre-mutation count while an optimistic update is showing.
    ULONGLONG recycle_refresh_at = 0;
    int recycle_refresh_left = 0;
    uint64_t recycle_ignore_items = 0;
    bool recycle_info_guard = false;
    uint32_t sidebarCollapsedMask = 0;
    struct SidebarFoldTrack {
        float from = 0.0f;
        float to = 0.0f;
        ULONGLONG started = 0;
    };
    std::unordered_map<int, SidebarFoldTrack> sidebarFoldTracks;
    app::SidebarProjectAnimation sidebarProjectAnimation;
    ui::BinaryTransition sidebarStarredAnimation;
    ui::BinaryTransition stagingTrayAnimation;
    uint32_t sidebarHiddenMask = 0;  // Section menu: hidden groups are not drawn.
    // Section display order (logical SidebarSectionId values). Header drags
    // rewrite it; the masks above are indexed by id, so they survive a reorder.
    std::vector<int> sidebarOrder = app::DefaultSidebarOrder();
    // Built-in quick-access links switched off in the section menu.
    uint32_t sidebarQuickAccessHiddenMask = 0;
    bool starredExpanded = true;
    float sidebarScroll = 0.0f;
    app::SidebarScrollbarFade sidebarScrollbarFade;
    app::StagingTray& tray;
    app::TrayMetadataWorkerState tray_metadata;
    app::PlacesCatalog& places;
    app::ContextMenuPrefs& ctxMenuPrefs;
    // Explorer COM/static menu session, caches, and delayed refresh state.
    app::ContextMenuController context_menu;
    app::AppPrefs& appPrefs;
    app::SystemIntegration systemIntegration;
    app::SearchHistory& searchHistory;
    app::SearchHistoryWriter& searchHistoryWriter;
    app::SettingsController settings;
    app::SettingsInputState settings_input;
    app::TabController tabs;
    app::TrayController tray_controller;
    GlobalSearchHotkey globalSearchHotkey;
    app::SingleInstanceCoordinator& single_instance;
    std::unordered_set<std::wstring> tagFallbackVolumes;
    std::unordered_set<std::wstring> tagAdsDiscoveryQueued;
    app::TagDiscoveryCache tagAdsDiscoveryChecked;
    ULONGLONG tagAdsLastDiscovery = 0;
    const void* tagAdsLastSnapshot = nullptr;
    std::wstring tagAdsLastViewPath;
    std::wstring tagAdsLastFilter;
    int tagAdsLastFirstRow = -1;
    int tagAdsLastLastRow = -1;
    index::IndexClient index;
    app::FolderSizes folderSizes;
    ChangeTrackingUi changes;
    index::NetworkAgentClient networkIndex;
    index::ContentSearchClient contentSearch;
    std::shared_ptr<ContentSelectionAction> contentSelectionAction;
    index::ContentSearchClient duplicateSearch;
    app::DuplicateScanSession duplicateScan;
    uint64_t dup_view_epoch = 0;
    std::wstring dup_view_language;
    std::vector<ui::DuplicateGroupView> dup_view_cache;
    std::vector<index::VolumeInfo> dup_volume_cache;
    ULONGLONG dup_volume_cache_tick = 0;
    bool dup_volume_cache_pending = false;
    app::SavedSearchStore& savedSearches;
    model::DisplayAliasSnapshot applied_display_aliases;
    std::shared_ptr<app::DisplayAliasSearchMailbox> display_alias_search_mailbox;
    struct PendingIndexSearch {
        index::Query query;
        index::SearchResult local;
        index::SearchResult network;
        std::vector<index::SupplementalFilenameHit> display_alias_hits;
        std::shared_ptr<const app::DisplayAliasSearchRequest> display_alias_request;
        bool local_ready = false;
        bool network_ready = false;
    };
    std::unordered_map<uint32_t, PendingIndexSearch> pendingIndexSearches;
    std::vector<index::Hit> paletteHits;
    size_t paletteTotal = 0;
    std::wstring paletteQuery;
    std::wstring paletteIssuedNeedle;
    std::wstring paletteIssuedPrefix;
    bool paletteIssuedFolders = false;
    uint32_t paletteSearchId = 0;
    uint32_t nextIndexReq = 1;
    bool paletteSearching = false;
    // Borrows clients and the request counter; destroy this window before them.
    GlobalSearchWindow globalSearchWindow;
    app::UncProbeScheduler probe_scheduler;

    // Resolved window appearance (system theme / shot override), not a saved preference.
    bool darkMode = false;
    unsigned settingsExpanded = ui::kSettingsDefaultExpandedMask;
    // Startup/shot fallback only. Explicit persisted selections are projected
    // directly from AppPrefs instead of copied into another preference slot.
    ui::ThemeMode themeOverride = ui::ThemeMode::Auto;
    ui::ThemeMode EffectiveThemeMode() const noexcept {
        if (shot.active || appPrefs.theme_mode < 0) return themeOverride;
        return appPrefs.theme_mode == 1 ? ui::ThemeMode::Light :
               appPrefs.theme_mode == 2 ? ui::ThemeMode::Dark : ui::ThemeMode::Auto;
    }
    bool safeMode = false;
    bool isolatedTest = false;
    bool contentIndexObserver = false;
    D2D1_COLOR_F accentColor;
    float scale = 1.0f;
    bool maximized = false;
    bool resized_off_console = false;
    app::WindowSizeLock window_size_lock;
    bool backdropActive = true;

    bool showFps = false;
    bool forceStatusPerformance = false; // --fps for this process only
    double lastFrameMs = 0.0;
    double lastFps = 0.0;
    std::deque<std::chrono::steady_clock::time_point> fpsWindow; // recent Present times
    double processCpuPercent = 0.0;
    double workingSetMb = 0.0;
    ULONGLONG processSampleTick = 0;
    uint64_t lastProcessTime100ns = 0;

    int hoverRow = -1;
    int hoverPaneIndex = -1;
    ULONGLONG ctxHoverSince = 0;
    int dropPaneIndex = -1;
    bool dropHeader = false;            // drop on pane title bar → open folder
    bool scrollbarHovered = false;
    bool scrollbarDragging = false;
    bool scrollbarHorizontal = false;
    bool scrollbarSidebar = false;
    int scrollbarDragStartX = 0;
    int scrollbarDragStartY = 0;
    float scrollbarGrabOffset = 0.0f;
    float scrollbarDragStartScroll = 0.0f;
    float scrollbarHoverWidth = 0.0f;
    double visualAnimationSampleMs = 0.0;
    float scrollbarHoverTarget = 0.0f;
    uint64_t sidebarFadeDeadline = 0;

    bool splitterDragging = false;
    int splitterDragIndex = -1;
    D2D1_RECT_F splitterParentBounds{};
    app::SplitOrientation splitterOrientation = app::SplitOrientation::Vertical;
    std::vector<app::SplitContainer*> splitterNodes;

    bool columnResizing = false;
    int columnResizeIndex = -1;
    int columnResizePane = -1;

    // Column view divider drag and click bookkeeping (app_column_view.cpp).
    bool stripResizing = false;
    int stripResizePane = -1;
    int stripResizeColumn = -1;
    int stripResizeStartX = 0;
    float stripResizeStartDip = 0.0f;
    ULONGLONG stripClickTick = 0;
    bool stripHScrolling = false;        // ancestor scrollbar thumb drag
    float stripHScrollStartDip = 0.0f;   // scroll_from_right_dip at press
    float stripHScrollRatio = 0.0f;      // strip px per thumb px
    float stripHScrollMaxDip = 0.0f;

    bool tabDragPending = false;
    bool tabDragging = false;
    bool window_caption_dragging = false;
    bool paneDragPending = false;
    bool paneDragging = false;
    int paneDragLayoutIndex = -1;
    int paneDragPaneIndex = -1;
    POINT paneDragStartPt{};
    int tabDragIndex = -1;               // window_tabs.items index of the dragged tab
    POINT tabDragStartPt{};
    int tabDragLastX = 0;
    float tabDragPressLeft = 0.0f;       // rest-slot left at press (for grab-offset follow)
    float tabDragFloatLeft = 0.0f;       // dragged tab left (px, cursor-delta driven)
    float tabFlowLeft = 0.0f;            // tab strip rest range / slot geometry (px)
    float tabFlowRight = 0.0f;
    float tabSlotW = 0.0f;
    float tabPitch = 0.0f;
    std::vector<int> tabOrder;           // display position -> window_tabs.items index
    int tabDragRunPos = 0;               // run start within tabOrder (group drags)
    int tabDragRunLen = 1;               // >1: the whole group run moves as a block
    bool tabDragFromChip = false;        // drag started on the group chip
    int tabDragGroupId = 0;              // chip drag: app::TabGroup::id
    float tabDragSlots = 1.0f;           // visual width of the drag block in slots
    float tabDragBlockW = 0.0f;          // >0: collapsed chip drag block (chip+gap, px)
    struct TabTrack { float start = 0.0f; int durationMs = 150; std::chrono::steady_clock::time_point t0; };
    std::unordered_map<const app::LayoutTab*, TabTrack> tabTracks;
    std::unordered_map<const app::LayoutTab*, float> tabOffsets;
    // Chip slide channel (px, key = app::TabGroup::id) for collapsed-group
    // drags: chips are px-positioned, so slot-unit tab offsets can't move them.
    std::unordered_map<int, TabTrack> chipTracks;
    std::unordered_map<int, float> chipOffsets;

    struct NameSelectionCycle {
        wchar_t letter = 0;
        uint64_t tab_identity = 0;
        uint64_t view_generation = 0;
        uint64_t selection_revision = 0;
    } nameSelectionCycle;

    // Smooth scroll animation.
    bool scrollAnimating = false;
    ui::SmoothScroll sidebarScrollMotion, detailsScrollMotion, horizontalScrollMotion;
    app::Tab* horizontalScrollTab = nullptr;
    std::wstring horizontalScrollPath;
    float scrollTargetY = 0.0f;
    float scrollVelocityY = 0.0f;
    bool keyboardScroll = false;
    D2D1_POINT_2F keyboardScrollFrom{};
    float keyboardScrollTargetX = 0.0f, keyboardScrollElapsedMs = 0.0f;
    std::chrono::steady_clock::time_point scrollLastUpdateTime;
    // Wheel velocity decays over this interval; no work runs after it settles.
    static constexpr double kScrollResponseMs = 105.0;

    ShotRequest shot;
    std::wstring open_path;   // explicit launch target; an empty launch opens Home
    std::optional<ResolvedOpenTarget> initial_external_open_target;
    Timing timing;
    std::unordered_map<std::wstring, std::wstring> gitRoots;

    // 1B-2 GUI verification: render the context menu to a PNG, no interaction.
    bool menushot = false;
    std::wstring menushot_out;
    // Menushot variant: pretend the active tab is a search results view.
    bool menushot_search = false;
    // GUI verification for the color picker popup (QFluent replica).
    bool colorpickshot = false;
    bool colorpickshot_dark = true;
    std::wstring colorpickshot_out;
    // Smoke test: open the interactive color picker dialog on launch.
    bool colorpickdialog = false;
    // GUI verification for the tray card deck: stage a few files pre-shot.
    bool shot_tray = false;
    int shot_tray_count = 4;
    // GUI verification for tab colors: three tabs, red/yellow/blue strips.
    bool shot_tab_colors = false;
    // GUI verification for pinned-tab spacing and the adjacent new-tab button.
    bool shot_pinned_tab = false;
    // GUI verification for the in-place tag rename field frame.
    bool shot_tag_rename = false;
    // GUI verification for the tag drag-reorder: stage a mid-drag frame.
    bool shot_tag_drag = false;
    // GUI verification for a rail hover hint (staged after the message pump).
    bool shot_tooltip = false;
    // GUI verification for the details panel: open it with a pre-selection.
    bool shot_details = false;
    bool shot_details_multi = false;
    float shot_scale_override = 0.0f;
    bool shot_high_contrast = false;

    std::mutex resultMutex;
    std::queue<app::WorkResult> results;

    HWND hwndAddressEdit = nullptr;
    bool addressEditing = false;
    bool addressSearching = false;
    bool searchHistoryOpen = false;
    bool searchHistoryPointerClosing = false;
    bool searchScopeOpen = false;
    bool searchOptionsOpen = false;
    bool searchScopePending = false;
    bool sidebarResizing = false;
    bool addressSearchComposing = false;
    ULONGLONG addressLiveDue = 0;
    ULONGLONG addressHistoryDue = 0;
    std::wstring addressLiveContext;
    std::wstring addressHistoryPath;
    bool addressSearchCurrent = false;
    bool addressSearchContent = false;
    bool searchOptionsPending = false;
    ULONGLONG contentStatusTick = 0;
    std::wstring contentStatusText;
    bool pinyinReadyLast = false;
    std::wstring addressSearchRoot;
    float addressSearchAnimation = 0.0f;
    float addressPathAnimation = 0.0f;
    std::wstring addressPathClosingText;
    std::wstring addressSearchClosingText;
    float addressScopeAnimation = 0.0f;
    ULONGLONG addressAnimationTick = 0;
    bool addressIgnoreKillFocus = false;
    HWND hwndFilterEdit = nullptr;
    bool filterEditing = false;
    bool filterIgnoreKillFocus = false;
    bool filterFocusPending = false;
    bool filterComposing = false;
    uint64_t filterDue = 0;
    app::Tab* filterTab = nullptr;
    uint64_t filterGeneration = 0;
    std::wstring filterContext;
    bool filterSelectMode = false;
    std::wstring filterSelectRestore;
    std::wstring filterCue;

    // Stage 1B-1: ops layer (queue + undo), inline rename overlay.
    ops::OpsManager ops;
    uint64_t opsCompleted = 0;
    std::unique_ptr<ui::FileOperationWindow> operationWindow;
    std::unique_ptr<ui::FileOperationWindow> operationHistoryWindow;
    std::unique_ptr<ui::OperationCenter> operationCenter;
    struct OperationCenterTaskSource {
        AppState* window = nullptr;
        HWND hwnd = nullptr;
        uint64_t task_id = 0;
        uint64_t display_id = 0;
    };
    std::vector<OperationCenterTaskSource> operationCenterSources;
    uint64_t nextOperationCenterId = 1;
    uint64_t operationUiTaskId = 0;
    uint64_t operationDismissedTaskId = 0;
    uint64_t conflictUiToken = 0;
    uint64_t deleteUiToken = 0;
    uint64_t lockedOperationPromptedTaskId = 0;
    bool lockedOperationPromptActive = false;
    uint64_t permissionOperationPromptedTaskId = 0;
    bool permissionOperationPromptActive = false;
    uint64_t deletesWithoutMutation = 0;
    bool operationAutoShown = false;
    bool operationPinnedByUser = false;
    std::chrono::steady_clock::time_point operationStartedAt{};
    std::chrono::steady_clock::time_point operationFinishedAt{};
    HWND hwndRenameEdit = nullptr;
    int renameIndex = -1;
    bool renameIgnoreKillFocus = false;
    bool renameClickCandidate = false;
    app::Pane* renameClickPane = nullptr;
    app::Tab* renameClickTab = nullptr;
    int renameClickIndex = -1;
    ULONGLONG renameClickDue = 0;
    ULONGLONG renameClickStarted = 0;
    std::wstring renameClickPath;
    HWND hwndTagRenameEdit = nullptr;
    app::TagId tagRenameId;
    bool tagRenameIgnoreKillFocus = false;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;

    // Stage 1B-2: Fluent menus, OLE drag & drop, breadcrumb segments.
    std::unique_ptr<ui::FluentMenu> menu;
    ui::WindowDropTarget* dropTarget = nullptr; // ref held by RegisterDragDrop
    int breadcrumbHover = -1;
    int hoverRegion = 0;
    int hoverControlIndex = -1;
    int hoverSubIndex = -1;
    ULONGLONG hoverSince = 0;
    POINT hoverPoint{};
    std::wstring tooltipText;
    std::wstring hoverPath;
    // Last caption text applied by BuildVm. Avoids a GetWindowText allocation
    // and SetWindowText round trip on every hit-test/view-model build.
    std::wstring windowTitleCache;
    // Last rendered layout, reused by non-mutating hit tests (cursor, hit-test
    // messages, hover) so a mouse move does not rebuild the full view model.
    ui::WindowViewModel hitTestVm;
    bool hitTestVmValid = false;
    int hitTestVmWidth = 0;
    int hitTestVmHeight = 0;
    bool mouseLeaveTracked = false;
    bool ncMouseLeaveTracked = false;
    // Name of the hovered sidebar row or section: the collapsed rail shows icons
    // only, so its tooltips read this.
    std::wstring hoverLabel;

    // Drag-over feedback state (rendered via WindowViewModel).
    int dropRow = -1;
    int dropBreadcrumb = -1;
    int dropSidebar = -1;
    bool dropTray = false;
    std::wstring dropBadge;
    float dropBadgeX = 0.0f;
    float dropBadgeY = 0.0f;
    std::wstring dropDestDir;                 // resolved drop destination ("" = none/tray)

    // Spring-loaded folder enter during drag-over (ui.md §7.8).
    int springRow = -1;
    ULONGLONG springStart = 0;
    bool springEntered = false;

    // Drag-out bookkeeping.
    bool dragPending = false;
    POINT dragStartPt{};
    int clickCollapseIndex = -1;
    bool clickToggleOnRelease = false;
    app::Pane* clickPane = nullptr;
    uint64_t clickTabIdentity = 0;
    uint64_t clickViewGeneration = 0;

    // Tag drag-reorder gesture (sidebar 标签组), QFluentKit TabBar model:
    // the dragged tag follows cursor deltas 1:1, swaps with a sibling when its
    // edge crosses the sibling's center (sibling slides 150 ms InOutQuad), and
    // on release slides home with a distance-proportional duration.
    bool tagDragPending = false;
    bool tagDragActive = false;
    POINT tagDragStartPt{};
    int tagDragTag = -1;                 // places.tags index of the dragged tag
    std::wstring tagDragPath;            // pulse:tag:<index> at press time
    int tagDragLastY = 0;
    float tagDragGrabDy = 0.0f;          // cursor y minus dragged slot top at activation
    float tagDragFloatTop = 0.0f;        // dragged slot top (px, cursor-delta driven)
    float tagDragY = 0.0f;               // dragged slot center for the renderer
    float tagFlowTop = 0.0f;             // tag flow range / slot geometry (px)
    float tagFlowBottom = 0.0f;
    float tagSlotH = 0.0f;
    float tagPitch = 0.0f;
    std::vector<int> tagOrder;           // display position -> places.tags index
    struct TagTrack { float start = 0.0f; int durationMs = 150; std::chrono::steady_clock::time_point t0; };
    std::unordered_map<std::wstring, TagTrack> tagTracks; // label -> slide track (slot units)
    std::unordered_map<std::wstring, float> tagOffsets;   // label -> current offset (slot units)
    // Insertion indicator line at the tentative gap's top edge; chases the
    // target slot with the same 180ms easeOutCubic as the sibling slides.
    bool tagGapVisible = false;
    float tagGapLineY = 0.0f;            // current animated position (px)
    float tagGapFrom = 0.0f;
    float tagGapTo = 0.0f;
    std::chrono::steady_clock::time_point tagGapT0{};

    bool starDragPending = false;
    bool starDragActive = false;
    POINT starDragStartPt{};
    std::wstring starDragPath;
    size_t starDragTarget = 0;

    // Sidebar section header drag: reorders the sections. The dragged section
    // stays in place (drawn raised) while an insertion line shows the new slot.
    bool groupDragPending = false;
    bool groupDragActive = false;
    POINT groupDragStartPt{};
    int groupDragId = -1;                // SidebarSectionId being dragged
    int groupDragToIndex = -1;           // target slot in sidebarOrder
    float groupGapLineY = 0.0f;          // insertion indicator (px, 0 = hidden)
    bool groupGapVisible = false;
    // Set when the press came from a header-less section's own row (starred root,
    // OneDrive account): a plain click navigates there instead of folding.
    std::wstring groupDragPath;

    // Quick-access pin drag: pinned folders reorder inside the section.
    bool pinDragPending = false;
    bool pinDragActive = false;
    POINT pinDragStartPt{};
    std::wstring pinDragPath;
    int pinDragRun = -1;                 // slot.run of the dragged row (highlight)
    int pinDragToIndex = -1;             // target gap among all quick-access rows
    float pinGapLineY = 0.0f;
    bool pinGapVisible = false;

    // Staging tray card stack: per-card animation state keyed by item path.
    // TickTrayDeck advances it on the 16 ms UI timer; the renderer receives
    // the current pose through WindowViewModel::tray_deck (TrayStackGeometry
    // maps it to pixels for both drawing and hit testing).
    enum class TrayMotion : uint8_t { None, ThrowOut, ThrowBack, Spring };
    enum class TrayExit : uint8_t { Fade, Tumble, Return };
    struct TrayCardAnim {
        std::wstring name;      // cached so exiting ghosts can still draw
        std::wstring folder;
        DWORD attrs = 0;
        bool is_dir = false;
        bool missing = false;
        bool metadata_pending = false;
        bool metadata_unavailable = false;
        bool cut = false;
        uint64_t size = 0;
        bool ghost = false;     // left the stack window, playing its exit
        TrayExit exit = TrayExit::Fade;
        double exit_started = 0;
        ULONGLONG exit_delay = 0;   // ms, staggered clear
        float exit_opacity = 1.0f;
        float depth = 0.0f;     // eases toward the window index (0 = top)
        float hover = 0.0f;     // 0..1 top-card lift + close badge
        float appear = 1.0f;    // 0 = dropping in, eases to 1
        float opacity = 1.0f;
        float fly = 0.0f;       // card widths
        float dx = 0.0f;        // DIPs
        float dy = 0.0f;
        float angle = 0.0f;     // degrees
        float shrink = 1.0f;
        TrayMotion motion = TrayMotion::None;
        double motion_started = 0;
        float from_fly = 0.0f, from_dx = 0.0f, from_dy = 0.0f, from_angle = 0.0f;
        float to_fly = 0.0f, to_dy = 0.0f, to_angle = 0.0f;
    };
    struct TrayPuff {
        double start = 0;
        float angle = 0.0f;
        float dist = 0.0f;
        float size = 1.0f;
    };
    struct TrayExitHint {
        TrayExit exit = TrayExit::Tumble;
        ULONGLONG delay = 0;
    };
    // Press-and-hold on the top card: follow the pointer, fling to the back.
    struct TrayDrag {
        bool pending = false;   // button down on the top card, not moved yet
        bool active = false;    // moved past the slop: card follows the pointer
        std::wstring path;
        int x0 = 0, y0 = 0;
        int last_x = 0;
        double last_t = 0;
        float vx = 0.0f;        // DIP/ms, smoothed
        float dx = 0.0f;        // DIPs
        float dy = 0.0f;
    };
    std::unordered_map<std::wstring, TrayCardAnim> trayCards;
    std::vector<TrayPuff> trayPuffs;
    std::unordered_map<std::wstring, TrayExitHint> trayExitHints; // consumed by the next tick
    TrayDrag trayDrag;
    std::wstring trayRaisePath; // stepping back: this card drops in on top
    float trayOpen = 0.0f;      // eased drag-over highlight
    float traySpread = 0.0f;    // eased stack fan-out while hovered
    double trayLastTick = 0;
    int trayDeckOffset = 0;     // cyclic index of the top card (newest-first order)
    int trayWheelAccum = 0;     // sub-notch wheel delta accumulator
    int viewWheelAccum = 0;
    app::Tab* viewWheelTab = nullptr;
    size_t trayDeckLastTotal = 0; // collect detection (stack resets to newest)

    // Right details panel (view-menu toggle, session-persisted).
    bool showDetailsPanel = false;
    std::weak_ptr<ui::TerminalSurface> presentedTerminal;
    bool showTerminalPanel = false;
    bool terminalFocused = false;
    bool terminalSelecting = false;
    bool terminalClosePressed = false;
    std::wstring terminalPressedLink;
    WPARAM terminalSuppressedChar = 0;
    float detailsPanelWidth = 340.0f;
    bool detailsPanelResizing = false;
    float detailsScroll = 0.0f;
    bool detailsPreviewOnly = false;
    // Preview generation on/off: off skips the preview child process entirely,
    // so no decode work happens for the selection at all.
    bool detailsPreviewEnabled = true;
    bool detailsPreviewPanning = false;
    float detailsPreviewExpansion = 0.0f;
    float detailsPreviewExpansionFrom = 0.0f;
    ULONGLONG detailsPreviewFoldStart = 0;
    // Collapsible sections: bit 0基本信息 1属性 2标签 3安全 4其他; 安全/其他 default collapsed.
    uint32_t detailsCollapsedMask = (1u << 1) | (1u << 3) | (1u << 4);
    // Per-selection probe cache (file times + star state), keyed by path.
    std::wstring detailsSelPath;
    uint64_t detailsWindowEpoch = app::NextDetailsWindowEpoch();
    uint64_t detailsRequestId = 0;
    uint64_t detailsProbeGeneration = 0;
    uint64_t detailsProbeViewGeneration = 0;
    ULONGLONG detailsProbeTick = 0;
    std::weak_ptr<const std::vector<fs::DirEntry>> detailsProbeSnapshot;
    bool detailsSelValid = false;
    FILETIME detailsCreated{}, detailsModified{}, detailsAccessed{};
    bool detailsStarred = false;
    std::wstring detailsTypeName; // shell type name (SHGFI_TYPENAME)
    // Async security/volume meta for the 安全/其他 sections (WM_DETAILS_META).
    std::wstring detailsMetaPath;
    std::wstring detailsOwner, detailsPermissions;
    std::wstring detailsDrive, detailsFileSystem, detailsFreeSpace;
    // Rubber-band (marquee) selection in the file list.
    bool marqueePending = false;
    bool marqueeActive = false;
    bool marqueeAdditive = false;
    WPARAM marqueeButton = 0;
    uint64_t marqueeTabIdentity = 0, marqueeViewGeneration = 0;
    bool rightMarqueeCancelled = false;
    app::Pane* blankClickPane = nullptr;
    app::Tab* blankClickTab = nullptr;
    uint64_t blankClickGeneration = 0;
    app::Pane* blankDoublePane = nullptr;
    app::Tab* blankDoubleTab = nullptr;
    uint64_t blankDoubleGeneration = 0;
    DWORD blankDoubleTime = 0;
    POINT blankDoublePoint{};
    bool blankDoublePending = false;
    POINT marqueeStart{};
    POINT marqueeCur{};
    std::unordered_set<int> marqueeBase;

    // Cut state mirrored into list rows (ui.md §5.2 rule 6: 55% opacity).
    std::vector<std::wstring> cutPaths;
    DWORD pendingCutClipboardSequence = 0;
    std::vector<std::wstring> pendingCutClipboardPaths;
    std::vector<std::wstring> completedCutClipboardPaths;

    // After a "new folder/file" op lands, select it and start renaming.
    std::wstring pendingRenameName;

    float columnResizeLastX = 0.0f;
    bool folder_size_sort_pending = false;
    ULONGLONG folder_size_sort_due = 0;
    std::shared_ptr<FolderSizesUiCache> folder_sizes_ui_cache;

};


struct ShellCtxItemsPayload {
    std::vector<ops::ShellMenuItem> items;
    bool partial = false;
    std::vector<std::wstring> slow_clsids;
};


// WM_DETAILS_META heap payload (posted by the details-panel probe thread).
// File times + SHGFI_TYPENAME + security/volume must stay off the UI thread —
// BuildVm / DBLCLK hit-test used to block on SHGetFileInfo before OpenWith.
struct DetailsMetaResult {
    std::wstring path;
    uint64_t window_epoch = 0, request_id = 0;
    bool attrs_valid = false;
    FILETIME created{};
    FILETIME modified{};
    FILETIME accessed{};
    std::wstring type_name;
    app::DetailsMeta meta;
};

inline AppState* GetAppState(HWND hwnd) {
    return reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

inline std::wstring ClipboardPath(const std::wstring& p) {
    return path::StripExtendedPathPrefix(p);
}

} // namespace pulse
