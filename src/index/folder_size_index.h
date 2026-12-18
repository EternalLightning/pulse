// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <vector>

namespace pulse::index {
// Retain totals for directories only. File metadata stays in the existing MFT
// index; an edit touches just the old and new ancestor chains.
class FolderSizeIndex {
public:
    struct Item { int32_t parent = -1; uint64_t bytes = 0; bool directory = false, alive = false; };
    void Reset() {
        valid_ = false;
        if (!totals_.empty()) decltype(totals_){}.swap(totals_);
    }
    bool Valid() const { return valid_; }
    uint64_t Builds() const { return builds_; }
    std::optional<uint64_t> Get(int32_t id) const {
        const auto it = totals_.find(id);
        return valid_ && it != totals_.end() ? std::optional(it->second) : std::nullopt;
    }
    template<class Read> bool Build(int32_t count, Read read) {
        Reset(); ++builds_;
        if (count < 0) return false;
        // Parents can follow their children. Give only live directories a sum
        // and a pending-child counter, retaining one slot number per node.
        constexpr int32_t absent = -1, file = -2;
        std::vector<int32_t> slots(static_cast<size_t>(count), absent);
        int32_t folders = 0;
        for (int32_t i = 0; i < count; ++i) {
            const auto n = read(i);
            if (!n.alive) continue;
            if (n.parent >= count || n.parent == i) return false;
            slots[i] = n.directory ? folders++ : file;
        }
        std::vector<uint64_t> sums(static_cast<size_t>(folders));
        std::vector<int32_t> pending(static_cast<size_t>(folders));
        for (int32_t i = 0; i < count; ++i) {
            if (slots[i] == absent) continue;
            const auto n = read(i);
            if (n.parent < 0 || slots[n.parent] == absent) continue;
            const auto parent = slots[n.parent];
            if (parent == file) return false;
            if (n.directory) ++pending[parent];
            else {
                if (UINT64_MAX - sums[parent] < n.bytes) return false;
                sums[parent] += n.bytes;
            }
        }
        // Finish a parent immediately when its last child completes. A cycle
        // leaves at least one pending directory and invalidates the result.
        for (int32_t i = 0; i < count; ++i) {
            int32_t id = i;
            while (slots[id] >= 0 && pending[slots[id]] == 0) {
                const auto slot = slots[id];
                pending[slot] = -1;
                if (totals_.empty()) totals_.reserve(static_cast<size_t>(folders));
                totals_.emplace(id, sums[slot]);
                id = read(id).parent;
                if (id < 0 || slots[id] == absent) break;
                const auto parent = slots[id];
                if (UINT64_MAX - sums[parent] < sums[slot]) { Reset(); return false; }
                sums[parent] += sums[slot];
                --pending[parent];
            }
        }
        valid_ = totals_.size() == static_cast<size_t>(folders);
        if (!valid_) Reset();
        return valid_;
    }
    template<class Read> void Replace(int32_t id, Item before, Item after, Read read) {
        if (!valid_) return;
        if (before.alive && after.alive && before.directory != after.directory) { Reset(); return; }
        const uint64_t old_size = before.directory ? Get(id).value_or(0) : before.bytes;
        const uint64_t new_size = after.directory ? (before.alive ? old_size : 0) : after.bytes;
        auto adjust = [&](int32_t parent, uint64_t bytes, bool add) {
            // Malformed chains must never hang the index service.
            for (size_t depth = 0; parent >= 0; ++depth) {
                if (depth > totals_.size()) return false;
                const auto n = read(parent);
                if (!n.alive) return true;
                const auto it = totals_.find(parent);
                if (it == totals_.end()) return false;
                auto& total = it->second;
                if (add ? UINT64_MAX - total < bytes : total < bytes) return false;
                if (add) total += bytes; else total -= bytes;
                parent = n.parent;
            }
            return true;
        };
        if ((before.alive && !adjust(before.parent, old_size, false)) ||
            (after.alive && !adjust(after.parent, new_size, true))) { Reset(); return; }
        if (after.alive && after.directory) totals_[id] = new_size;
        else if (totals_.erase(id) && totals_.empty()) decltype(totals_){}.swap(totals_);
    }
private:
    bool valid_ = false;
    uint64_t builds_ = 0;
    std::unordered_map<int32_t, uint64_t> totals_;
};
}
