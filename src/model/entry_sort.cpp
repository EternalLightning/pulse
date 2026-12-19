// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "entry_sort.h"
#include "../common/known_folder_labels.h"
#include "../common/path_utils.h"
#include <shlwapi.h>
#pragma comment(lib, "shlwapi.lib")
#include <algorithm>
#include <cwctype>
#include <string_view>

namespace pulse::model {

namespace {

std::wstring_view ExtensionView(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    if (dot == std::wstring::npos || dot == 0 || dot + 1 >= name.size()) return {};
    return std::wstring_view(name).substr(dot + 1);
}

int ExtensionCompare(const std::wstring& a, const std::wstring& b) {
    const std::wstring_view ea = ExtensionView(a);
    const std::wstring_view eb = ExtensionView(b);
    const size_t n = std::min(ea.size(), eb.size());
    for (size_t i = 0; i < n; ++i) {
        const wint_t ca = std::towlower(ea[i]);
        const wint_t cb = std::towlower(eb[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (ea.size() == eb.size()) return 0;
    return ea.size() < eb.size() ? -1 : 1;
}

int NameCompare(const std::wstring& a, const std::wstring& b) {
    int cmp = StrCmpLogicalW(a.c_str(), b.c_str());
    if (cmp == 0) cmp = wcscmp(a.c_str(), b.c_str());
    return cmp;
}

const std::wstring& DisplaySortName(const fs::DirEntry& entry, std::wstring_view parent) {
    if (!entry.is_dir || entry.change_record_only) return entry.name;
    const auto& folders = pulse::path::KnownFolderLabels();
    const auto* folder = !entry.full_path.empty()
        ? pulse::path::FindKnownFolderLabel(entry.full_path, folders)
        : !parent.empty() && !parent.starts_with(L"pulse:")
            ? pulse::path::FindKnownFolderChildLabel(parent, entry.name, folders) : nullptr;
    if (folder) {
        const auto& label = l10n::Get(folder->label);
        if (!label.empty()) return label;
    }
    return entry.name;
}

int EntryNameCompare(const fs::DirEntry& a, const fs::DirEntry& b, std::wstring_view parent) {
    if (parent.empty() && pulse::path::IsDriveRootPath(a.full_path) &&
        pulse::path::IsDriveRootPath(b.full_path)) {
        return NameCompare(pulse::path::StripExtendedPathPrefix(a.full_path),
                           pulse::path::StripExtendedPathPrefix(b.full_path));
    }
    const int cmp = NameCompare(DisplaySortName(a, parent), DisplaySortName(b, parent));
    return cmp != 0 ? cmp : NameCompare(a.name, b.name);
}

} // namespace

bool EntryLess(const fs::DirEntry& a, const fs::DirEntry& b,
               SortColumn col, SortDirection dir, std::wstring_view parent) {
    return EntryLess(a, b, col, dir, FolderSortMode::FoldersFirst, parent);
}

bool EntryLess(const fs::DirEntry& a, const fs::DirEntry& b,
               SortColumn col, SortDirection dir, FolderSortMode folders,
               std::wstring_view parent, bool flat, const SecondarySort& secondary,
               const EntrySortSize* left_size, const EntrySortSize* right_size) {
    const bool a_folder = a.is_dir || (!a.link_target.empty() && a.link_target_is_dir);
    const bool b_folder = b.is_dir || (!b.link_target.empty() && b.link_target_is_dir);
    // FoldersFirst pins folders above the direction flip below; FollowDirection
    // feeds the group through it so descending order sends folders down.
    if (!flat && (col != SortColumn::Mtime || !secondary.Levels().empty()) && a_folder != b_folder) {
        if (folders == FolderSortMode::FoldersFirst) return a_folder;
        if (folders == FolderSortMode::FollowDirection)
            return (dir == SortDirection::Desc) ? !a_folder : a_folder;
    }
    const auto compare = [&](SortColumn column, SortDirection direction) -> int {
        switch (column) {
        case SortColumn::Name:
            return EntryNameCompare(a, b, parent);
        case SortColumn::Size: {
            // Unknown totals stay last within their group in either direction.
            if (left_size && right_size && left_size->known != right_size->known)
                return (left_size->known == (direction == SortDirection::Asc)) ? -1 : 1;
            const auto left = left_size ? left_size->bytes : a.size;
            const auto right = right_size ? right_size->bytes : b.size;
            return (left > right) - (left < right);
        }
        case SortColumn::Mtime:
            return CompareFileTime(&a.mtime, &b.mtime);
        case SortColumn::Type:
            return ExtensionCompare(a.name, b.name);
        case SortColumn::Path: {
            if (!flat) return _wcsicmp(a.full_path.c_str(), b.full_path.c_str());
            const auto left = path::RelativeParentPath(parent, a.full_path);
            const auto right = path::RelativeParentPath(parent, b.full_path);
            if (left.empty() || right.empty()) return static_cast<int>(right.empty()) - static_cast<int>(left.empty());
            return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
                right.data(), static_cast<int>(right.size()), TRUE) - CSTR_EQUAL;
        }
        }
        return 0;
    };
    int cmp = compare(col, dir);
    if (cmp == 0) {
        for (const auto& level : secondary.Levels()) {
            cmp = compare(level.column, level.direction);
            if (cmp) return level.direction == SortDirection::Desc ? cmp > 0 : cmp < 0;
        }
        if (col != SortColumn::Name) cmp = EntryNameCompare(a, b, parent);
    }
    if (flat && cmp == 0) cmp = wcscmp(a.full_path.c_str(), b.full_path.c_str());
    if (dir == SortDirection::Desc) cmp = -cmp;
    return cmp < 0;
}

} // namespace pulse::model
