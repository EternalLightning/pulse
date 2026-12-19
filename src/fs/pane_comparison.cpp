// SPDX-License-Identifier: Apache-2.0
#include "pane_comparison.h"
#include "cloud_state.h"
#include "../common/unique_resource.h"
#include <algorithm>
#include <cstring>
#include <map>

namespace pulse::fs {
namespace {
using D = PaneDifference;

struct NameLess {
    bool operator()(std::wstring_view a, std::wstring_view b) const {
        return CompareStringOrdinal(a.data(), static_cast<int>(a.size()),
            b.data(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
    }
};

struct CloseFile {
    void operator()(HANDLE file) const noexcept { CloseHandle(file); }
};

using File = UniqueResource<HANDLE, nullptr, CloseFile>;

bool StillCurrent(HANDLE file, const DirEntry& row) {
    BY_HANDLE_FILE_INFORMATION info{};
    return GetFileInformationByHandle(file, &info) &&
        !(info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
        !IsCloudPlaceholder(info.dwFileAttributes) &&
        CompareFileTime(&info.ftLastWriteTime, &row.mtime) == 0 &&
        ((static_cast<uint64_t>(info.nFileSizeHigh) << 32) | info.nFileSizeLow) == row.size;
}

File OpenFileForComparison(const std::wstring& parent, const DirEntry& row) {
    auto path = NormalizePath(parent);
    if (!path.ends_with(L'\\')) path += L'\\';
    path += row.name;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN |
        FILE_FLAG_OPEN_NO_RECALL, nullptr);
    return File(file == INVALID_HANDLE_VALUE ? nullptr : file);
}

D CompareBytes(const std::array<std::wstring, 2>& paths, const DirEntry& a, const DirEntry& b,
               std::vector<char>& buffer, const std::atomic_bool& cancelled) {
    if (a.cloud_recall || b.cloud_recall || IsCloudPlaceholder(a.attrs | b.attrs)) return D::Unverified;
    const auto left = OpenFileForComparison(paths[0], a);
    if (!left.get() || !StillCurrent(left.get(), a) || cancelled.load()) return D::Unverified;
    const auto right = OpenFileForComparison(paths[1], b);
    if (!right.get() || !StillCurrent(right.get(), b)) return D::Unverified;
    constexpr DWORD block = 128 * 1024;
    if (buffer.empty()) buffer.resize(2 * block);
    for (uint64_t remaining = a.size; remaining; ) {
        const DWORD wanted = static_cast<DWORD>(std::min<uint64_t>(remaining, block));
        DWORD n = 0;
        if (cancelled.load() || !ReadFile(left.get(), buffer.data(), wanted, &n, nullptr) || n != wanted ||
            cancelled.load() || !ReadFile(right.get(), buffer.data() + block, wanted, &n, nullptr) || n != wanted)
            return D::Unverified;
        if (std::memcmp(buffer.data(), buffer.data() + block, wanted)) return D::Content;
        remaining -= wanted;
    }
    return StillCurrent(left.get(), a) && StillCurrent(right.get(), b) ? D::Equal : D::Unverified;
}
} // namespace

PaneComparison ComparePaneSnapshots(const std::array<SnapshotPtr, 2>& snapshots,
    const std::array<std::wstring, 2>& paths, bool content, const std::atomic_bool& cancelled) {
    PaneComparison result;
    struct Pair {
        std::array<size_t, 2> index{SIZE_MAX, SIZE_MAX};
        bool ambiguous = false;
    };
    std::map<std::wstring_view, Pair, NameLess> pairs;
    for (size_t side = 0; side < 2; ++side) {
        const auto& rows = *snapshots[side];
        result.sides[side].rows.resize(rows.size(), D::Ambiguous);
        for (size_t i = 0; i < rows.size(); ++i) {
            if (cancelled.load()) return {};
            auto& pair = pairs[rows[i].name];
            if (pair.index[side] != SIZE_MAX) pair.ambiguous = true;
            pair.index[side] = i;
        }
    }
    std::vector<char> buffer;
    for (const auto& entry : pairs) {
        if (cancelled.load()) return {};
        if (entry.second.ambiguous) {
            ++result.unverified;
            continue;
        }
        const auto [i, j] = entry.second.index;
        D value;
        if (i == SIZE_MAX || j == SIZE_MAX) {
            value = i == SIZE_MAX ? D::RightOnly : D::LeftOnly;
        } else {
            const auto& a = (*snapshots[0])[i];
            const auto& b = (*snapshots[1])[j];
            if (a.is_dir != b.is_dir) value = D::Type;
            else if (a.is_reparse || b.is_reparse || ((a.attrs | b.attrs) & FILE_ATTRIBUTE_REPARSE_POINT))
                value = D::Unverified;
            else if (a.is_dir) value = D::BothFolders;
            else if (a.size != b.size) value = content ? D::Content : D::Size;
            else if (content) value = CompareBytes(paths, a, b, buffer, cancelled);
            else {
                const auto order = CompareFileTime(&a.mtime, &b.mtime);
                value = order > 0 ? D::Newer : order < 0 ? D::Older : D::Match;
            }
        }
        if (i != SIZE_MAX) result.sides[0].rows[i] = value;
        if (j != SIZE_MAX) result.sides[1].rows[j] = value == D::Newer ? D::Older : value == D::Older ? D::Newer : value;
        if (IsDifference(value)) ++result.differences;
        if (IsUnverified(value)) ++result.unverified;
    }
    return result;
}
} // namespace pulse::fs
