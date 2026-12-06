// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/path_utils.h"
#include "../ipc/picker_protocol.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pulse::ui {

inline std::wstring_view PickerPathLeaf(std::wstring_view path) {
    return path.substr(path.find_last_of(L'\\') + 1);
}

struct PickerPathLess {
    bool operator()(std::wstring_view left, std::wstring_view right) const {
        return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
            right.data(), static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
    }
};

class FilePickerBasket {
public:
    explicit FilePickerBasket(bool events) : budget_(events
        // FileOk carries both the selected and the validated paths, plus folder and filename.
        ? (ipc::picker::kMaxMessageBytes - 4 * ipc::picker::kMaxStringUnits - 68) / 2
        : ipc::picker::kMaxMessageBytes - 52) {}

    const std::vector<std::wstring>& Paths() const { return paths_; }

    bool Add(std::wstring path) {
        if (path.empty() || path.size() > ipc::picker::kMaxStringUnits) return false;
        if (Find(path) != paths_.end()) return true;
        if (paths_.size() >= ipc::picker::kMaxPaths || bytes_ + WireBytes(path) > budget_ ||
            !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path.data(), static_cast<int>(path.size()),
                nullptr, 0, nullptr, nullptr)) return false;
        bytes_ += WireBytes(path);
        paths_.push_back(std::move(path));
        return true;
    }

    void Remove(std::wstring_view path) {
        const auto found = Find(path);
        if (found == paths_.end()) return;
        bytes_ -= WireBytes(*found);
        paths_.erase(found);
    }

    void Clear() {
        paths_.clear();
        bytes_ = 0;
    }

private:
    static size_t WireBytes(std::wstring_view path) { return 4 + 2 * path.size(); }

    std::vector<std::wstring>::const_iterator Find(std::wstring_view path) const {
        return std::ranges::find_if(paths_, [path](const std::wstring& existing) {
            return pulse::path::EqualInsensitive(existing, path);
        });
    }

    std::vector<std::wstring> paths_;
    size_t bytes_ = 0;
    size_t budget_;
};

} // namespace pulse::ui
