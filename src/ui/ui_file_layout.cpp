// SPDX-License-Identifier: Apache-2.0

#include "ui_renderer.h"
#include "ui_renderer_internal.h"
#include "photo_layout.h"

namespace pulse::ui {

struct MainRenderer::PhotoViewCache {
    std::weak_ptr<const std::vector<fs::DirEntry>> snapshot;
    std::weak_ptr<const PaneViewModel::FilterMap> filter;
    std::wstring path;
    uint64_t owner = 0, revision = 0, thumbnails = 0;
    size_t count = 0;
    std::shared_ptr<PhotoLayout> layout;
    std::pair<int, int> visible{-1, -1};
    uint32_t pixels = 0;

    static uint64_t Revision(const PaneViewModel& vm) {
        return vm.content_results ? vm.content_results->Revision() : vm.snapshot ? 0 : vm.view_generation;
    }
    bool Matches(const PaneViewModel& vm) const {
        return owner == vm.navigation_owner && path == vm.path && count == vm.EntryCount() &&
            revision == Revision(vm) &&
            !snapshot.owner_before(vm.snapshot) && !vm.snapshot.owner_before(snapshot) &&
            !filter.owner_before(vm.filter_map) && !vm.filter_map.owner_before(filter);
    }
};

ViewLayout MainRenderer::MakeFileLayout(const PaneViewModel& vm, const D2D1_RECT_F& rows,
                                       float scroll_x, float scroll_y, bool paint_groups) const {
    if (IsPhotoView(vm.view_mode)) {
        const auto found = std::find_if(photo_views_.begin(), photo_views_.end(),
            [&](const auto& cache) { return cache && cache->Matches(vm); });
        const float width = std::max(1.0f, rows.right - rows.left);
        const size_t count = vm.EntryCount();
        if (found == photo_views_.end()) {
            auto& item = photo_views_.back();
            item = std::make_shared<PhotoViewCache>();
            item->owner = vm.navigation_owner;
            item->path = vm.path;
            item->snapshot = vm.snapshot;
            item->filter = vm.filter_map;
            item->revision = PhotoViewCache::Revision(vm);
            item->count = count;
            item->layout = std::make_shared<PhotoLayout>(static_cast<int>(count), width, scale_, vm.view_mode);
        }
        const auto end = found == photo_views_.end() ? found : found + 1;
        std::rotate(photo_views_.begin(), end - 1, end);
        auto& cache = *photo_views_.front();
        cache.layout->Resize(width, scale_, vm.view_mode);
        const auto make = [&] {
            return ViewLayout(vm.view_mode, rows, count, 0, scroll_y, scale_, 0, nullptr, nullptr, false, cache.layout);
        };
        // Only the painting pass adopts newly decoded dimensions. Input uses
        // the last presented geometry, even if a response arrived meanwhile.
        if (paint_groups && count && vm.rename_index < 0 && !vm.marquee_active) {
            const auto visible = make().VisibleRange();
            const auto revision = thumbnail_cache_.ContentRevision();
            const auto pixels = PhotoPixels(vm.view_mode, scale_);
            if (cache.thumbnails != revision || cache.visible != visible || cache.pixels != pixels) {
                cache.thumbnails = revision;
                cache.visible = visible;
                cache.pixels = pixels;
                for (int i = visible.first; i >= 0 && i <= visible.second; ++i) {
                    const int source = vm.SourceIndex(i);
                    if (source < 0 || (vm.content_results && !vm.content_results->Ready(static_cast<size_t>(source)))) continue;
                    const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
                    if (!entry.record_only && !entry.is_dir)
                        cache.layout->SetAspect(i, thumbnail_cache_.CachedThumbnailAspect(
                            entry.path, entry.attrs, pixels, entry.modified_value, entry.size_value));
                }
                cache.layout->Commit();
            }
        }
        return make();
    }
    return ViewLayout(vm.view_mode, rows, paint_groups ? vm.GroupedEntryCount() : vm.EntryCount(),
        scroll_x, scroll_y, scale_, ListRowHeightDip(vm, rows), vm.date_groups.get(),
        vm.file_group_positions.get(), paint_groups);
}

} // namespace pulse::ui
