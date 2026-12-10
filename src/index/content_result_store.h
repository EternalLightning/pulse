// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "content_search.h"
#include "../fs/fs_enum.h"
#include "../model/content_result_rows.h"
#include <functional>
#include <memory>
#include <vector>

namespace pulse::index {
// Per-query disk spool. Only a bounded set of display pages lives in memory.
// Append is called by the IPC reader, never by the window thread.
class ContentResultStore : public model::ContentResultRows {
public:
    struct Row { fs::DirEntry entry; std::wstring snippet; uint64_t file_id=0, spool_sequence=0; };
    using Filter = std::function<bool(const fs::DirEntry&)>;
    struct Selection {
        std::vector<std::pair<size_t, Row>> rows;
        std::vector<int> matches;
        uint64_t page_epoch = UINT64_MAX;
        DWORD error = 0;
    };
    static constexpr size_t kPageSize = 256, kCachePages = 8;
    ContentResultStore(HWND notify, UINT message);
    ~ContentResultStore() override;
    bool Append(const std::vector<ContentHit>& hits);
    bool StreamUpsert(const std::vector<ContentHit>& hits, ContentResultSort sort, bool descending);
    bool ApplyChanges(const std::vector<ContentHit>& hits, ContentResultSort sort, bool descending);
    size_t Count() const override;
    size_t RawCount() const;
    bool SameContents(const ContentResultStore& other, HANDLE cancel) const;
    uint64_t Revision() const override;
    DWORD Error() const;
    bool Filtering() const;
    bool Sorting() const;
    bool Get(size_t index, Row& row) const;
    bool Ready(size_t index) const override;
    void Prefetch(size_t index) const override;
    bool GetForDisplay(size_t index, fs::DirEntry& entry, std::wstring& snippet) const override;
    void SetFilter(Filter filter);
    void SetSort(ContentResultSort sort, bool descending);
    void Resolve(std::vector<int> indices, bool all, size_t count,
                 std::function<void(Selection)> complete);
    void FindPath(std::wstring path,std::function<void(int)> complete);
    void FindIdentity(uint64_t file_id,std::function<void(int)> complete);
    void Match(Filter filter,std::function<void(Selection)> complete);
    // The callback may update selection fields, but must not access cached pages.
    bool ApplyMatches(const Selection& selection,
                      const std::function<void(const std::vector<int>&)>& apply) const;
    void Sum(std::vector<int> indices,bool all,size_t count,std::function<void(uint64_t,DWORD)> complete);
    size_t CachedRows() const;
    std::wstring CachePath() const;
private:
    bool UpsertChanges(const std::vector<ContentHit>& hits, ContentResultSort sort, bool descending,
                       bool streaming, bool retain_order = false);
    struct Impl;
    std::shared_ptr<Impl> impl_;
};
} // namespace pulse::index
