// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../model/view_mode.h"
#include <d2d1.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

namespace pulse::ui {

inline float PhotoHeight(model::ViewMode mode) noexcept {
    constexpr float heights[] = {88, 128, 180, 260};
    return heights[PhotoSize(mode)];
}

inline uint32_t PhotoPixels(model::ViewMode mode, float scale) noexcept {
    const float edge = PhotoHeight(mode) * scale;
    return edge <= 144 ? 256u : edge <= 224 ? 384u : 512u;
}

// Blank pages share one template. Only pages visited by the thumbnail
// decoder get their own cells. Page boundaries bound the cost of repacking
// as more aspect ratios become available and allow random scrollbar jumps.
class PhotoLayout {
    static constexpr int kPage = 64;
    struct Page {
        std::array<float, kPage> aspects{};
        std::array<D2D1_RECT_F, kPage> cells{};
        float height = 0;
        bool dirty = true;
    };
public:
    PhotoLayout(int count, float width, float scale, model::ViewMode mode)
        : count_(count), pages_((count + kPage - 1) / kPage), tops_(pages_.size() + 1) {
        if (count % kPage) pages_.back() = std::make_unique<Page>();
        Resize(width, scale, mode);
    }

    void Resize(float width, float scale, model::ViewMode mode) {
        if (width_ == width && scale_ == scale && mode_ == mode) return;
        width_ = width;
        scale_ = scale;
        mode_ = mode;
        Pack(blank_, kPage);
        for (auto& page : pages_) if (page) page->dirty = true;
        first_dirty_ = 0;
        Commit();
    }

    void SetAspect(int index, float aspect) {
        if (index < 0 || index >= count_ || !std::isfinite(aspect) || aspect <= 0) return;
        const size_t p = index / kPage;
        auto& page = pages_[p];
        if (!page) page = std::make_unique<Page>();
        auto& saved = page->aspects[index % kPage];
        if (saved == aspect) return;
        saved = aspect;
        page->dirty = true;
        first_dirty_ = std::min(first_dirty_, p);
    }

    void Commit() {
        for (size_t p = first_dirty_; p < pages_.size(); ++p) {
            auto& page = pages_[p];
            if (page && page->dirty)
                Pack(*page, std::min(kPage, count_ - static_cast<int>(p) * kPage));
            tops_[p + 1] = tops_[p] + (page ? page->height : blank_.height);
        }
        first_dirty_ = pages_.size();
    }

    float Height() const noexcept { return tops_.back(); }
    D2D1_RECT_F Cell(int index) const noexcept {
        if (index < 0 || index >= count_) return {};
        const size_t p = index / kPage;
        auto rc = (pages_[p] ? *pages_[p] : blank_).cells[index % kPage];
        rc.top += tops_[p];
        rc.bottom += tops_[p];
        return rc;
    }

    // First cell whose bottom edge is below y, or count_ past the last row.
    int First(float y) const noexcept {
        int lo = 0, hi = count_;
        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;
            if (Cell(mid).bottom <= y) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
    // A row may be taller than the nominal row height used for overscan.
    int End(float y) const noexcept {
        int lo = 0, hi = count_;
        while (lo < hi) {
            const int mid = lo + (hi - lo) / 2;
            if (Cell(mid).top < y) lo = mid + 1;
            else hi = mid;
        }
        return lo;
    }
    int At(float x, float y, bool nearest = false) const noexcept {
        int i = First(y);
        if (nearest && i == count_ && count_) i = First(Cell(count_ - 1).top);
        for (; i < count_; ++i) {
            const auto rc = Cell(i);
            if (x < rc.right) return i;
            if (i + 1 == count_ || Cell(i + 1).top != rc.top) return nearest ? i : -1;
        }
        return -1;
    }
private:
    void Pack(Page& page, int count) const {
        const float target = PhotoHeight(mode_) * scale_;
        const float gutter = std::min(12.0f * scale_, width_ * 0.2f);
        const float caption = 34.0f * scale_;
        float y = 0;
        // A long panorama / tall screenshot stays fitted inside a bounded
        // slot, so one extreme image cannot squeeze out all nearby captions.
        const auto ratio = [&](int i) {
            return page.aspects[i] ? std::clamp(page.aspects[i], 0.55f, 3.2f) : 1.25f;
        };
        for (int first = 0; first < count;) {
            int end = first;
            float sum = 0;
            while (end < count) {
                const float next = sum + ratio(end);
                const float remaining = width_ - (end - first) * gutter;
                if (end > first && remaining - sum * target < next * target + gutter - remaining) break;
                sum = next;
                ++end;
            }
            const float available = width_ - (end - first) * gutter;
            const float height = std::min(available / sum, end == count ? target : target * 1.4f);
            float x = 0;
            for (int i = first; i < end; ++i) {
                const float right = std::min(width_, x + height * ratio(i) + gutter);
                page.cells[i] = {x, y, right, y + height + caption};
                x = right;
            }
            first = end;
            y += height + caption;
        }
        page.height = y;
        page.dirty = false;
    }

    int count_;
    std::vector<std::unique_ptr<Page>> pages_;
    std::vector<float> tops_;
    size_t first_dirty_ = 0;
    Page blank_;
    float width_ = 0, scale_ = 0;
    model::ViewMode mode_ = model::ViewMode::Photos;
};

} // namespace pulse::ui
