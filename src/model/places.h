// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// places.h — Workspaces, color tags, network pins (plan.md stage 2 / ui.md §7.5–7.7).
#pragma once
#include "../fs/fs_enum.h"
#include "display_aliases.h"
#include "view_mode.h"
#include <cstdint>
#include <atomic>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <condition_variable>
#include <mutex>
#include <memory>
#include <optional>
#include <thread>
#include <windows.h>

namespace pulse::model {

using TagId = std::wstring;

enum class TagSelectionState { None, Mixed, All };

struct Workspace {
    std::wstring name;
    std::wstring root;
    int layout = 0;
    std::vector<std::wstring> pane_paths;
    std::vector<ViewMode> pane_views;
    int focused_pane = 0; // Index in the visible split-tree order.
};

struct ColorTag {
    TagId id;
    std::wstring name;
    uint32_t rgb = 0xEF4444;
    std::vector<std::wstring> paths;
};

struct TagAdsRecord {
    TagId id;
    std::wstring name;
    uint32_t rgb = 0;
};

struct NetworkPlace {
    std::wstring name;
    std::wstring unc;
    fs::NetStatus status = fs::NetStatus::Unknown;
    DWORD rtt_ms = 0;
};

enum class PlaceItemKind { Unknown = 0, File, Folder };

struct StarredItem {
    std::wstring path;
    PlaceItemKind kind = PlaceItemKind::Unknown;
    std::wstring badge;
    uint32_t badge_rgb = 0x0078D4;
};

inline constexpr uint32_t kDefaultBadgeRgb = 0x0078D4;

struct QuickAccessBadge {
    std::wstring path;
    std::wstring badge;
    uint32_t badge_rgb = kDefaultBadgeRgb;
};

struct RecentItem {
    std::wstring path;
    PlaceItemKind kind = PlaceItemKind::Unknown;
    uint64_t opened_at = 0; // UTC FILETIME ticks.
};

enum class RecentFilter { All = 0, Folders, Files };

struct TagAdsUpdate {
    std::wstring path;
    std::vector<std::wstring> tag_names;
    std::vector<TagAdsRecord> tags;
};

class PlacesCatalog {
public:
    PlacesCatalog() = default;
    ~PlacesCatalog();
    std::vector<Workspace> workspaces;
    DisplayAliasSnapshot display_aliases;
    std::vector<ColorTag> tags;
    std::vector<NetworkPlace> networks;
    std::vector<std::wstring> quick_access_paths;
    std::vector<std::wstring> quick_access_order;
    std::vector<StarredItem> starred_items;
    std::vector<QuickAccessBadge> quick_access_badges;
    std::vector<RecentItem> recent_items;
    int active_workspace = -1;
    bool persist = true; // self-test can disable disk writes

    void EnsureDefaults();
    bool Load();
    bool Save() const;
    std::wstring ToJson() const;

    int FindWorkspace(const std::wstring& root) const;
    // Most specific pinned root containing this filesystem path; -1 for virtual/outside paths.
    int FindWorkspaceForPath(const std::wstring& path) const;
    int PinWorkspace(const std::wstring& root, const std::wstring& name, int layout,
                     const std::vector<std::wstring>& pane_paths,
                     const std::vector<ViewMode>& pane_views = {}, int focused_pane = 0);
    bool RenameWorkspace(const std::wstring& root, const std::wstring& name);
    bool UnpinWorkspace(int index);
    bool UnpinWorkspace(const std::wstring& root);
    void UpdateWorkspaceSnapshot(int index, int layout, const std::vector<std::wstring>& pane_paths,
                                 const std::vector<ViewMode>& pane_views = {}, int focused_pane = 0);

    int FindNetwork(const std::wstring& unc) const;
    int PinNetwork(const std::wstring& unc, const std::wstring& name);
    void SetNetworkStatus(const std::wstring& unc, fs::NetStatus status, DWORD rtt_ms);
    const std::vector<std::wstring>& HiddenSidebarNetworks() const noexcept { return hidden_sidebar_networks_; }
    void HideSidebarNetwork(std::wstring path);
    void RestoreSidebarNetworks();

    bool ToggleTag(int tag_index, const std::wstring& path);
    bool SetTagged(int tag_index, const std::wstring& path, bool tagged);
    bool SetTaggedBatch(int tag_index, const std::vector<std::wstring>& paths, bool tagged,
                        std::vector<TagAdsUpdate>* deferred_ads = nullptr);
    bool ToggleTagBatch(int tag_index, const std::vector<std::wstring>& paths,
                        std::vector<TagAdsUpdate>* deferred_ads = nullptr);
    bool PathHasTag(const std::wstring& path, int tag_index) const;
    std::vector<int> TagsForPath(const std::wstring& path) const;
    const std::vector<int>* TagIndicesForPath(const std::wstring& path) const;
    using TagIndex = std::unordered_map<std::wstring, std::vector<int>>;
    const std::shared_ptr<const TagIndex>& TagIndexSnapshot() const { return tag_index_; }
    static const std::vector<int>* TagIndicesForPath(const TagIndex& index, const std::wstring& path);
    const ColorTag* FindTag(const TagId& id) const;
    int FindTagIndex(const TagId& id) const;
    TagId ResolveTagRef(const std::wstring& ref) const;
    std::vector<std::wstring> PathsForTag(const TagId& id) const;

    TagId CreateTag(const std::wstring& name, uint32_t rgb);
    bool CanEditTags() const noexcept { return tag_saves_enabled_; }
    bool RenameTag(const TagId& id, const std::wstring& name);
    bool SetTagColor(const TagId& id, uint32_t rgb);
    size_t DeleteTag(const TagId& id, std::vector<TagAdsUpdate>* deferred_ads = nullptr);
    bool SetTagsBatch(const TagId& id, const std::vector<std::wstring>& paths, bool tagged,
                      std::vector<TagAdsUpdate>* deferred_ads = nullptr);
    TagSelectionState GetSelectionState(const TagId& id,
                                        const std::vector<std::wstring>& paths) const;
    void RemapPaths(const std::wstring& old_path, const std::wstring& new_path);
    void CloneAssignments(const std::wstring& source, const std::wstring& destination);
    void RemoveAssignments(const std::wstring& path, bool include_descendants);

    bool IsQuickAccessPinned(const std::wstring& path) const;
    bool SetQuickAccessPinned(const std::vector<std::wstring>& paths, bool pinned);
    // Moves any visible quick-access row to a gap in the current display list.
    bool ReorderQuickAccess(const std::vector<std::wstring>& visible,
                            const std::wstring& path, size_t position);
    size_t QuickAccessRank(const std::wstring& path) const;
    const QuickAccessBadge* FindQuickAccessBadge(const std::wstring& path) const;
    // Empty text and the default color restore the sidebar entry's default badge.
    bool SetQuickAccessBadge(const std::wstring& path, const std::wstring& text,
                             uint32_t rgb);

    bool IsStarred(const std::wstring& path) const;
    const StarredItem* FindStarred(const std::wstring& path) const;
    StarredItem* FindStarred(const std::wstring& path);
    bool ToggleStarred(const std::wstring& path,
                       PlaceItemKind kind = PlaceItemKind::Unknown);
    bool SetStarredBadge(const std::wstring& path, const std::wstring& text,
                         uint32_t rgb);
    bool SetStarredKind(const std::wstring& path, PlaceItemKind kind);
    bool ReorderStarredFolder(const std::wstring& path, size_t folder_position);
    std::vector<std::wstring> StarredPaths() const;
    std::vector<std::wstring> StarredFolderPaths() const;

    void RecordRecent(const std::wstring& path, PlaceItemKind kind);
    const RecentItem* FindRecent(const std::wstring& path) const;
    bool SetRecentKind(const std::wstring& path, PlaceItemKind kind);
    bool RemoveRecent(const std::wstring& path);
    bool ClearRecent();
    std::vector<RecentItem> RecentItems(RecentFilter filter = RecentFilter::All) const;
    std::vector<std::wstring> RecentFolderPaths(size_t limit = 16) const;
    bool FlushPendingSave(bool force = false) const;

    void MergeAdsRecords(const std::wstring& path,
                         const std::vector<TagAdsRecord>& records,
                         const std::vector<std::wstring>& legacy_names = {});
    void ReadAdsIntoCatalog(const std::wstring& path);
    uint64_t TagRevision() const noexcept { return tag_revision_; }
    void TagsReordered();

private:
    struct SaveSnapshot {
        std::vector<Workspace> workspaces;
        std::vector<ColorTag> tags;
        std::vector<NetworkPlace> networks;
        std::vector<std::wstring> hidden_sidebar_networks;
        std::vector<std::wstring> quick_access_paths;
        std::vector<std::wstring> quick_access_order;
        std::vector<StarredItem> starred_items;
        std::vector<QuickAccessBadge> quick_access_badges;
        std::vector<RecentItem> recent_items;
        int active_workspace = -1;
        bool persist = true;
    };

    void RebuildTagIndex();
    void RebuildStarIndex();
    void CommitTagChanges(const std::vector<std::wstring>& paths,
                          std::vector<TagAdsUpdate>* deferred_ads);
    void QueueTagSave() const;
    static bool SaveTagFile(const std::vector<ColorTag>& tags);
    void StopTagWriter();
    SaveSnapshot CaptureSaveSnapshot() const;
    static bool SaveSnapshotFile(const SaveSnapshot& snapshot);
    static std::wstring SnapshotJson(const SaveSnapshot& snapshot);
    void QueuePlacesSave() const;
    void StopPlacesWriter();
    void MarkPlacesDirty() const;

    std::vector<std::wstring> hidden_sidebar_networks_;
    std::shared_ptr<const TagIndex> tag_index_;
    std::unordered_set<std::wstring> starred_index_;
    mutable std::atomic<ULONGLONG> places_save_due_{0};
    uint64_t tag_revision_ = 1;
    bool tag_saves_enabled_ = true; // Failed tag loads keep the fallback catalog read-only.
    bool places_saves_enabled_ = true;
    mutable std::mutex tag_save_mutex_;
    mutable std::condition_variable tag_save_cv_;
    mutable std::optional<std::vector<ColorTag>> pending_tag_save_;
    mutable std::thread tag_save_thread_;
    mutable bool tag_save_stop_ = false;
    mutable std::mutex places_save_mutex_;
    mutable std::condition_variable places_save_cv_;
    mutable std::optional<std::pair<SaveSnapshot, uint64_t>> pending_places_save_;
    mutable std::thread places_save_thread_;
    mutable bool places_save_stop_ = false;
    mutable std::mutex places_save_io_mutex_;
    mutable std::atomic<uint64_t> places_save_revision_{0};
};

inline std::wstring MakeStarredPath() { return L"pulse:starred"; }
inline std::wstring MakeRecentPath() { return L"pulse:recent"; }
inline std::wstring MakeRecyclePath() { return L"pulse:recycle"; }
inline std::wstring MakeHomePath() { return L"pulse:home"; }
inline std::wstring MakeTagPath(const TagId& id) { return L"pulse:tag:" + id; }
inline std::wstring MakeTagPath(int i) { return L"pulse:tag:" + std::to_wstring(i); }
inline std::wstring MakeSearchPath(const std::wstring& q) { return L"pulse:search:" + q; }
inline std::wstring MakeWorkspacePath(int i) { return L"pulse:workspace:" + std::to_wstring(i); }
inline std::wstring MakeSettingsPath(std::wstring_view page = L"general") {
    return L"pulse:settings:" + std::wstring(page);
}
bool ParsePulsePath(const std::wstring& path, std::wstring* kind, std::wstring* rest);

bool WriteTagAdsV2(const std::wstring& path, const std::vector<TagAdsRecord>& tags);
std::vector<std::wstring> ReadTagAds(const std::wstring& path, bool* readable = nullptr);
std::vector<TagAdsRecord> ReadTagAdsV2(const std::wstring& path, bool* readable = nullptr);

} // namespace pulse::model
