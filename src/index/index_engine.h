// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// index_engine.h — Filename index: mmap base + heap delta (优化.md R1).
//
// V12 compresses filename postings with bucket-local delta varints. The base is read-only;
// USN/RDCW mutations append to a small heap delta. Search holds one shared snapshot through authorization
// and never waits on Status()/Count(). V7-V11 snapshots remain readable and
// trigger a background rebuild to repair visibility and disconnected parent links.
#pragma once
#include "index_postings.h"
#include "usn_stream.h"
#include "filename_timing.h"
#include "index_feed.h"
#include "folder_size_index.h"
#include "folder_size_protocol.h"
#include "index_config.h"
#include "../model/search_expression.h"
#include "index_types.h"
#include "index_delta.h"
#include "change_tracking.h"
#include "change_feed_history.h"
#include "../common/localization.h"
#include <atomic>
#include <bit>
#include <cstdint>
#include <condition_variable>
#include <functional>
#include <memory>
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include <windows.h>
#include <winioctl.h>

namespace pulse::index {
struct IndexStatusText {
    std::wstring english;
    std::wstring chinese;
};

#pragma pack(push, 1)
struct Node {
    int32_t parent = -1;
    uint32_t off = 0;
    uint16_t len = 0;
    uint8_t flags = 0;
    uint8_t pad = 0;
    uint32_t unused = 0;
};
struct Attr {
    uint32_t mtime = 0; // Unix seconds; 0 = unknown
    uint64_t size = 0;
};
struct DiskHeader {
    char magic[4];
    uint32_t ver;
    uint32_t node_count;
    uint32_t vol_count;
    uint64_t built_unix;
    uint64_t nodes_off;
    uint64_t attrs_off;
    uint64_t pool_off;
    uint64_t pool_chars;
    uint64_t vols_off;
    uint64_t frn_off;
    uint64_t frn_count;
    uint64_t child_order_off;
    uint64_t name_order_off;   // 0 = absent (v8+)
    uint64_t size_order_off;   // 0 = absent
    uint64_t mtime_order_off;  // 0 = absent
    uint64_t prefix1_off;      // 65537 u32 starts + IDs; V12 starts are byte offsets into delta varints
    uint64_t prefix2_off;
};
struct DiskVol {
    uint16_t letter = 0;
    uint16_t kind = 0;
    uint32_t frn_count = 0;
    uint64_t item_count = 0;
    uint64_t journal_id = 0;
    int64_t next_usn = 0;
    int32_t root_idx = -1;
    int32_t first_idx = 0; // v9: inclusive start of this volume's DFS span
    uint64_t frn_off = 0;
    wchar_t volume_id[64]{};
};
struct DiskFrn {
    uint64_t frn = 0;
    int32_t idx = -1;
    int32_t pad = 0;
};
#pragma pack(pop)

static_assert(sizeof(Node) == 16, "v6 node is 16 bytes");
static_assert(sizeof(Attr) == 12, "v6 attr is 12 bytes");
static_assert(sizeof(DiskHeader) == 128, "v8 header fills the 128-byte prefix");

// Optional, response-local diagnostics; never serialized to the search protocol.
struct SearchDiagnostics {
    uint64_t query_wait_us = 0;
    uint64_t index_wait_us = 0;
    uint64_t match_us = 0;
    uint64_t path_us = 0;
    uint64_t authorize_us = 0;
    uint64_t page_us = 0;
    uint64_t emit_us = 0;
    uint64_t total_us = 0;
    size_t raw_candidates = 0;
    size_t examined = 0;
    size_t authorized = 0;
    bool cache_hit = false;
    bool sorted_page_hit = false;
};

class Engine {
public:
    Engine() = default;
    ~Engine() { Stop(); }
    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void Start(HWND notify, UINT msg);
    void StartFixture(HWND notify, UINT msg, std::wstring root) { fixture_root_ = std::move(root); Start(notify,msg); }
    void RequestStop() { running_ = false; if (change_signal_) SetEvent(change_signal_); }
    void Stop();

    // should_stop ends authorization traversal; a denied candidate alone never stops it.
    SearchResult Search(const Query& q, const std::atomic<uint32_t>* latest = nullptr,
                        uint32_t expected = 0,
                        const std::function<bool(const std::wstring&)>& authorize = {},
                        const std::function<bool()>& should_stop = {},
                        SearchDiagnostics* diagnostics = nullptr) const;
    size_t Count() const { return indexed_.load(); }
    bool Ready() const { return ready_.load(); }
    bool PinyinReady() const { return pinyin_ready_.load(); }
    uint64_t Revision() const { return revision_.load(); }
    FileFeedPage ReadFeed(bool changes, const std::wstring& root, uint64_t epoch, uint64_t cursor) const;
    std::vector<IndexedFolderSize> FolderSizes(const std::vector<std::wstring>& paths,
        const std::function<bool(const std::wstring&)>& authorize = {});
    IndexStatusText StatusTranslations() const;
    std::vector<VolumeInfo> Volumes() const;
    void RequestRebuild();
    ChangeState ChangeCoverage(const std::wstring& path) const;
    void SetChangeLease(const std::wstring& owner, bool enabled);
    ChangeTracker& Changes() { return changes_; }
    void AddForTest(std::wstring path, std::wstring name, bool is_dir,
                    uint64_t size = 0, uint64_t mtime = 0);

private:
    FolderSizeIndex folder_sizes_;
    bool folder_size_usn_update_ = false;
    std::atomic<bool> folder_size_gap_{false};
    FolderSizeIndex::Item FolderSizeItem(int32_t id) const;
    ChangeTracker changes_;
    std::mutex change_seed_mutex_;
    std::unordered_set<std::wstring> change_seed_owners_;
    void SeedChanges(const std::wstring& owner);
    void SeedPendingChanges();
    std::unordered_map<std::wstring, std::wstring> walk_pending_renames_;
    friend struct EngineTestAccess;

    struct FrnNode {
        uint64_t frn = 0;
        uint64_t parent = 0;
        uint64_t size = 0;
        uint64_t mtime = 0;
        std::wstring name;
        int32_t index = -1;
        bool is_dir = false;
        uint8_t name_type = 0xFF;
    };
    static constexpr uint8_t kFlagDir = 1;
    static constexpr uint8_t kFlagHidden = 2;
    static constexpr uint8_t kFlagDeleted = 4;

    struct Store {
        std::vector<wchar_t> pool;
        std::vector<Node> nodes;
        std::vector<Attr> attrs;
        void Clear() { pool.clear(); nodes.clear(); attrs.clear(); }
        void Shrink() { pool.shrink_to_fit(); nodes.shrink_to_fit(); attrs.shrink_to_fit(); }
    };

    struct MappedFile {
        HANDLE file = INVALID_HANDLE_VALUE;
        HANDLE mapping = nullptr;
        const uint8_t* view = nullptr;
        size_t size = 0;
        const DiskHeader* hdr = nullptr;
        const Node* nodes = nullptr;
        const Attr* attrs = nullptr;
        const wchar_t* pool = nullptr;
        uint32_t n = 0;
        const DiskVol* vols = nullptr;
        uint32_t nvol = 0;
        const DiskFrn* frns = nullptr;
        uint32_t nfrn = 0;
        const int32_t* child_order = nullptr;
        const int32_t* name_order = nullptr;
        const int32_t* size_order = nullptr;
        const int32_t* mtime_order = nullptr;
        const uint32_t* prefix1_start = nullptr; // 65537 entries
        const int32_t* prefix1_ids = nullptr;
        bool prefix1_all_chars = false;
        const uint32_t* prefix2_start = nullptr;
        const int32_t* prefix2_ids = nullptr;
        const uint8_t* prefix1_bytes = nullptr;
        const uint8_t* prefix2_bytes = nullptr;
        void Close();
        ~MappedFile() { Close(); }
        MappedFile() = default;
        MappedFile(const MappedFile&) = delete;
        MappedFile& operator=(const MappedFile&) = delete;
    };

#if defined(PULSE_INDEX_LEGACY_QUERY_SHARDS)
    struct QueryShard {
        std::wstring volume_id;
        int32_t first = 0;
        int32_t last = 0;
        std::unique_ptr<MappedFile> mapped;
    };

#endif

    struct VolState {
        std::unordered_map<uint64_t, std::wstring> tracking_paths;
        wchar_t letter = 0;
        VolumeKind kind = VolumeKind::Other;
        std::wstring volume_id;
        uint64_t item_count = 0;
        uint64_t journal_id = 0;
        bool folder_size_current = false;
        int64_t next_usn = 0;
        int32_t root_idx = -1;
        int32_t first_idx = 0;
        const DiskFrn* frn_base = nullptr;
        uint32_t frn_base_n = 0;
        std::vector<DiskFrn> frn_new;
        std::vector<std::pair<uint64_t, int32_t>> frn_build; // MFT rebuild only
    };

    bool BuildMftTree(VolState vol, uint64_t root_frn, std::vector<FrnNode> nodes);
    bool NeedsSearchRebuildLocked() const;

    struct Patch {
        int32_t parent = -1;
        uint32_t off = 0;
        uint16_t len = 0;
        uint8_t flags = 0;
        bool has_meta = false;
        bool has_name = false;
        bool has_attr = false;
        Attr attr{};
    };

    const Patch* FindPatch(int32_t id) const {
        if (patches_.empty()) return nullptr;
        const auto it = patches_.find(id);
        return it == patches_.end() ? nullptr : &it->second;
    }

    struct MatchSet {
        std::vector<int32_t> ids;
        std::vector<uint64_t> bits;
        size_t total = 0;
        int32_t universe = 0;
        bool dense = false;
        void Clear();
        void Begin(int32_t n);
        void Add(int32_t i);
        template <class Fn>
        void ForEachWhile(Fn fn, size_t skip = 0) const {
            if (!dense) {
                for (size_t i = skip; i < ids.size(); ++i) if (!fn(ids[i])) return;
                return;
            }
            for (size_t w = 0; w < bits.size(); ++w) {
                uint64_t x = bits[w];
                if (skip) {
                    const size_t count = std::popcount(x);
                    if (skip >= count) {
                        skip -= count;
                        continue;
                    }
                    for (; skip; --skip) x &= x - 1;
                }
                while (x) {
                    const unsigned b = static_cast<unsigned>(std::countr_zero(x));
                    if (!fn(static_cast<int32_t>(w * 64 + b))) return;
                    x &= x - 1;
                }
            }
        }
    };

    void Worker();
    std::wstring fixture_root_;
    void StartJournalStreams();
    std::map<std::wstring, std::unique_ptr<UsnStream>> journal_streams_;
    std::unordered_map<std::wstring, std::pair<uint64_t, int64_t>> journal_catch_up_targets_;
    HANDLE change_signal_ = nullptr;
    std::atomic<uint64_t> revision_{1};
    std::atomic<uint64_t> feed_epoch_{(GetTickCount64() << 20) ^ GetCurrentProcessId()};
    uint64_t snapshot_epoch_ = feed_epoch_.load();
    uint64_t feed_sequence_ = 0;
    ChangeFeedHistory feed_changes_;
    void RecordFeed(const ChangeRecord& record);
    void CaptureMemoryState();
    void GapFeed() { changes_.Gap(); ++feed_epoch_; ++snapshot_epoch_; folder_size_gap_ = true; }
    void PinyinWorker();
    void RequestPinyinBuildLocked();
    void StopPinyinWorker();
    bool TryLoadCache();
    void MergeBase(bool force, const char* reason = "forced");
    const char* MaintenanceMergeReason(ULONGLONG now, uint64_t delta_bytes) const;
    bool CompactNamePoolLocked(ULONGLONG now);
    void RecoverFailedVolumes(const std::vector<VolumeInfo>& volumes, ULONGLONG now,
                              const std::function<bool(const VolumeInfo&)>& rebuild);
    void FlushDeltas();
    void OpenDeltasLocked();
    void CloseDeltas();
    void ReplayDeltasLocked();
    DeltaLog* DeltaFor(wchar_t letter);
    void FullRebuild(const char* reason = "requested_or_watch_gap");
    bool IndexVolumeMft(const VolumeInfo& volume);
    bool RebuildVolumeMft(const VolumeInfo& volume);
    void WalkTree(int32_t parent, const std::wstring& dir, int depth);
    bool FlattenLocked(Store& out, std::vector<VolState>& vols_out) const;
    bool WriteIndexFile(const std::wstring& path, const Store& s,
                        const std::vector<VolState>& vols, uint64_t built_unix) const;
    bool WriteBuildIndexFile(const std::wstring& path, uint64_t built_unix);
#if defined(PULSE_INDEX_LEGACY_QUERY_SHARDS)
    void WriteVolumeShards(const Store& aggregate, const std::vector<VolState>& vols,
                           uint64_t built_unix) const;
#endif
    bool MapIndexFile(const std::wstring& path, std::unique_ptr<MappedFile>& out) const;
    void AdoptMappedLocked(std::unique_ptr<MappedFile> mapped);
#if defined(PULSE_INDEX_LEGACY_QUERY_SHARDS)
    void RefreshQueryShardsLocked();
    const QueryShard* QueryShardForLocked(int32_t id) const;
    Node QueryNodeAtLocked(int32_t id) const;
    Attr QueryAttrAtLocked(int32_t id) const;
    std::wstring_view QueryNameOfLocked(int32_t id) const;
    bool MatchQueryNodeLocked(int32_t id, const CompiledQuery& query, int32_t prefix_node,
                              bool folders_only, bool use_attrs) const;
#else
    Node QueryNodeAtLocked(int32_t id) const { return NodeAt(id); }
    Attr QueryAttrAtLocked(int32_t id) const { return AttrAt(id); }
    std::wstring_view QueryNameOfLocked(int32_t id) const { return NameOf(id); }
    bool MatchQueryNodeLocked(int32_t id, const CompiledQuery& query, int32_t prefix_node,
                              bool folders_only, bool use_attrs) const {
        return MatchNodeLocked(id, query, prefix_node, folders_only, use_attrs);
    }
#endif
    std::wstring BuildQueryPathLocked(int32_t id, std::vector<std::wstring_view>& parts) const;
    std::wstring BuildQueryPathLocked(int32_t id) const {
        std::vector<std::wstring_view> parts;
        return BuildQueryPathLocked(id, parts);
    }
    void RebuildChildMapLocked();
    bool CommitMappedFile(const std::wstring& path);

    void CollectMatchesLocked(const CompiledQuery& cq, int32_t prefix_node,
                              bool folders_only, bool use_attrs,
                              MatchSet& out, const std::atomic<uint32_t>* latest,
                              uint32_t expected) const;
    void NarrowMatchesLocked(const CompiledQuery& cq, int32_t prefix_node,
                             bool folders_only, bool use_attrs,
                             const MatchSet& prev, MatchSet& out,
                             const std::atomic<uint32_t>* latest, uint32_t expected) const;
    bool SearchResultLessLocked(int32_t a, int32_t b, ResultSort sort, bool desc) const;
    void PartialSortPage(std::vector<int32_t>& ids, size_t offset, size_t limit,
                         ResultSort sort, bool desc) const;

    void StartWalkWatches(const std::vector<std::wstring>& roots);
    void StopWalkWatches();
    void PollWalkWatches();
    uint64_t ApplyNotifyLocked(const std::wstring& root, const BYTE* buf, DWORD len);

    bool CatchUpVolume(VolState& v, bool* changed, bool* structural = nullptr);
    DWORD ApplyUsnBatch(VolState& v, const BYTE* records, size_t bytes, int64_t next,
                        bool* changed, bool* structural, uint64_t& applied);
    enum class UsnApply : uint8_t { None, Attr, Structure };
    UsnApply ApplyUsnLocked(VolState& v, const USN_RECORD_V2* rec);
    bool IsIndexNoiseLocked(const VolState& v, const USN_RECORD_V2* rec) const;
    void ResolveIndexDirFrn();
    bool InSubtreeLocked(int32_t node, int32_t ancestor) const;
    int32_t SubtreeEndLocked(int32_t node) const;
    bool IsInactiveVolumeRootLocked(int32_t root) const;
    bool VolumeSpan(const VolState& v, int32_t& lo, int32_t& hi) const;
    int32_t FindByFrnLocked(const VolState& v, uint64_t frn) const;
    static void MapFrnLocked(VolState& v, uint64_t frn, int32_t idx);

    int32_t AddNodeLocked(Store& s, int32_t parent, std::wstring_view name, uint8_t flags,
                          uint64_t frn = 0, uint64_t size = 0, uint64_t mtime_ft = 0,
                          bool index_live = false, VolState* vol = nullptr);
    int32_t FindChildLiveLocked(int32_t parent, std::wstring_view name) const;
    static int32_t FindChildInStore(const Store& s, int32_t parent, std::wstring_view name);
    int32_t EnsureChainLocked(Store& s, const std::wstring& path, bool leaf_is_dir,
                              bool index_live);
    std::wstring BuildPathLocked(int32_t node) const;
    int32_t ResolvePathLocked(const std::wstring& path) const;
    bool MatchNodeLocked(int32_t i, const CompiledQuery& q, int32_t prefix_node,
                         bool folders_only, bool use_attrs) const;
    void UpdateVolumeVisibilityLocked(const std::vector<VolumeInfo>& active, bool only_hide = false);
    void InvalidateFilterLocked() { ++filter_epoch_; if (!folder_size_usn_update_) folder_sizes_.Reset(); }
    void SetStatus(IndexStatusText text);
    void SetStatus(l10n::StringId id);
    bool IsExcludedPath(std::wstring_view path) const;
    static bool ShouldSkipName(std::wstring_view name);
    void RefreshSubtreeVisibilityLocked(int32_t root, DeltaLog* delta);
    void PingNotify(bool force = false);

    int32_t BaseCount() const { return map_ ? static_cast<int32_t>(map_->n) : 0; }
    int32_t LiveCount() const { return BaseCount() + static_cast<int32_t>(live_.nodes.size()); }
    bool IsTomb(int32_t i) const;
    Node NodeAt(int32_t i) const;
    Attr AttrAt(int32_t i) const;
    void SetAttrLocked(int32_t id, Attr attr);
    void SetMetaLocked(int32_t id, int32_t parent, uint8_t flags);
    void SetNameLocked(int32_t id, std::wstring_view name);
    std::wstring_view NameOf(int32_t i) const;
    void RenameNodeLocked(int32_t id, int32_t old_parent, int32_t parent,
                          uint8_t flags, std::wstring_view name);
    void MarkDeletedLocked(int32_t id);
    void ChildMapAdd(int32_t parent, std::wstring_view name, int32_t idx);
    void ChildMapRemove(int32_t parent, std::wstring_view name, int32_t idx);

    HWND notify_ = nullptr;
    UINT notify_msg_ = 0;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> ready_{false};
    std::atomic<bool> building_{false};
    std::atomic<bool> rebuild_requested_{false};
    std::atomic<size_t> indexed_{0};
    std::atomic<ULONGLONG> last_notify_{0};

    mutable std::shared_mutex mutex_;
    mutable std::mutex query_mu_;
    mutable std::mutex status_mu_;
    IndexStatusText status_;

    std::unique_ptr<MappedFile> map_;
#if defined(PULSE_INDEX_LEGACY_QUERY_SHARDS)
    // Legacy duplicate snapshots exist only in the isolated storage comparison target.
    std::vector<QueryShard> query_shards_;
    bool query_shards_ready_ = false;
    bool use_volume_query_shards_ = false;
#endif
    Store live_;  // tests: full store; after mmap: delta only
    Store build_;
    std::vector<VolState> vols_;
    std::vector<VolState> build_vols_;
    std::vector<int32_t> inactive_volume_roots_;
    std::unordered_set<int32_t> tombstones_;
    std::unordered_map<int32_t, Patch> patches_;
    std::unordered_multimap<uint64_t, int32_t> child_map_;
    std::unordered_map<wchar_t, std::unique_ptr<DeltaLog>> delta_logs_;
    size_t deleted_ = 0;
    size_t pool_waste_ = 0;
    ULONGLONG name_pool_retry_after_tick_ = 0;
    uint64_t built_unix_ = 0;
    bool delta_replay_failed_ = false;
    bool base_parent_changed_ = false;
    uint64_t index_dir_frn_ = 0;
    std::wstring index_directory_;
    wchar_t index_dir_letter_ = 0;
    std::atomic<bool> merging_{false};
    size_t struct_changes_ = 0;
    ULONGLONG last_merge_tick_ = 0;
    ULONGLONG merge_retry_after_tick_ = 0;
    ULONGLONG last_struct_tick_ = 0;
    ULONGLONG last_delta_flush_tick_ = 0;
    std::unordered_map<std::wstring, ULONGLONG> volume_retry_after_;
    FilenameTiming filename_timing_;

    struct WalkWatch {
        std::wstring path;
        HANDLE dir = INVALID_HANDLE_VALUE;
        HANDLE event = nullptr;
        OVERLAPPED ov{};
        std::vector<BYTE> buf;
    };
    std::vector<WalkWatch> watches_;
    std::vector<std::wstring> walk_roots_;
    std::vector<std::wstring> excluded_paths_;

    // Auxiliary IDs are tied to one immutable filename snapshot, never persisted
    // in the filename format. Mutable names always use the current overlay.
    std::thread pinyin_thread_;
    std::mutex pinyin_build_mutex_;
    std::condition_variable pinyin_build_cv_;
    std::atomic<uint64_t> pinyin_request_{0};
    std::atomic<bool> pinyin_stopping_{false};
    std::atomic<bool> pinyin_ready_{false};
    mutable const MappedFile* pinyin_snapshot_ = nullptr;
    mutable uint32_t pinyin_version_ = 0;
    mutable postings::IdList pinyin_chinese_ids_;
    mutable std::vector<postings::IdList> pinyin_pair_ids_;
    mutable uint64_t filter_epoch_ = 1;
    struct SortedPage {
        ResultSort sort = ResultSort::Index;
        bool descending = false;
        size_t offset = 0;
        std::vector<int32_t> ids;
    };
    mutable std::mutex sorted_page_mu_;
    // The filter and its raw candidates stay together after query_mu_ is released.
    // Authorization is per response and must never be cached here.
    struct SearchCache {
        uint64_t epoch = 0;
        std::wstring needle, path_prefix;
        bool folders_only = false;
        CompiledQuery query;
        MatchSet matches;
        mutable std::shared_ptr<const SortedPage> sorted;
    };
    mutable std::shared_ptr<const SearchCache> cache_;
};

} // namespace pulse::index
