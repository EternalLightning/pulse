// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/fs_enum.h"
#include "../index/search_result_order.h"
#include "../model/display_aliases.h"
#include "../ui/view_layout.h"
#include <algorithm>
#include <cwctype>

namespace pulse::global_search {

enum class Sort { Relevance, Name, Modified, Size, Path, Type };
enum class Group { None, Type, Location, Modified };

struct Row {
    std::wstring name, path, snippet;
    bool directory = false;
    uint64_t size = 0, modified = 0;
    uint32_t line = 0;
    size_t rank = 0;
};

inline std::wstring Location(const Row& row) {
    return path::StripExtendedPathPrefix(fs::ParentPath(row.path));
}

inline std::wstring Extension(const Row& row) {
    const auto dot = row.name.find_last_of(L'.');
    if (row.directory || dot == std::wstring::npos || dot == 0 || dot + 1 == row.name.size()) return {};
    auto extension = row.name.substr(dot);
    for (auto& c : extension) c = static_cast<wchar_t>(std::towlower(c));
    return extension;
}

inline std::wstring ModifiedDay(uint64_t modified) {
    if (!modified) return {};
    const FILETIME time{static_cast<DWORD>(modified), static_cast<DWORD>(modified >> 32)};
    SYSTEMTIME utc{}, local{};
    if (!FileTimeToSystemTime(&time, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    wchar_t date[16]{};
    swprintf_s(date, L"%04u-%02u-%02u", local.wYear, local.wMonth, local.wDay);
    return date;
}

inline std::wstring_view DisplayName(const Row& row, const model::DisplayAliasSnapshot& aliases) {
    const auto alias = model::FindDisplayAlias(aliases, row.path);
    return alias.empty() ? std::wstring_view(row.name) : alias;
}

inline void OrderResults(std::vector<Row>& rows, std::vector<ui::DateGroup>& groups, Sort sort,
    bool descending, Group group, const model::DisplayAliasSnapshot& aliases) {
    groups.clear();
    if (sort == Sort::Relevance && group == Group::None) {
        const auto by_rank = [](const Row& a, const Row& b) { return a.rank < b.rank; };
        if (!std::is_sorted(rows.begin(), rows.end(), by_rank)) std::stable_sort(rows.begin(), rows.end(), by_rank);
        return;
    }
    struct Key {
        size_t index = 0;
        int group_bucket = 0;
        std::wstring group_label, extension;
    };
    std::vector<Key> keys;
    keys.reserve(rows.size());
    const auto& unavailable = l10n::Get(l10n::StringId::Unavailable);
    for (size_t index = 0; index < rows.size(); ++index) {
        const auto& row = rows[index];
        auto& key = keys.emplace_back();
        key.index = index;
        if (sort == Sort::Type || group == Group::Type) key.extension = Extension(row);
        switch (group) {
        case Group::None: break;
        case Group::Type:
            key.group_bucket = row.directory ? 0 : 1;
            key.group_label = row.directory ? l10n::Get(l10n::StringId::TypeFolder) :
                key.extension.empty() ? l10n::Get(l10n::StringId::TypeFile) : key.extension;
            break;
        case Group::Location:
            key.group_label = Location(row);
            break;
        case Group::Modified:
            key.group_label = ModifiedDay(row.modified);
            key.group_bucket = key.group_label.empty() ? 1 : 0;
            break;
        }
    }
    const auto compare_groups = [group](const Key& a, const Key& b) {
        if (a.group_bucket != b.group_bucket) return a.group_bucket < b.group_bucket ? -1 : 1;
        if (group == Group::Modified) return b.group_label.compare(a.group_label);
        if (a.group_label == b.group_label) return 0;
        return CompareStringOrdinal(a.group_label.c_str(), -1, b.group_label.c_str(), -1, TRUE) - CSTR_EQUAL;
    };
    std::stable_sort(keys.begin(), keys.end(), [&](const Key& a, const Key& b) {
        if (const int cmp = compare_groups(a, b)) return cmp < 0;
        const auto& left = rows[a.index];
        const auto& right = rows[b.index];
        int cmp = 0;
        switch (sort) {
        case Sort::Relevance: break;
        case Sort::Name: cmp = index::CompareSearchNames(DisplayName(left, aliases), DisplayName(right, aliases)); break;
        case Sort::Path: cmp = index::CompareSearchNames(left.path, right.path); break;
        case Sort::Type:
            if (left.directory != right.directory) return left.directory;
            cmp = a.extension.compare(b.extension);
            break;
        case Sort::Size:
            if (left.directory != right.directory) return !left.directory;
            cmp = left.size < right.size ? -1 : left.size > right.size ? 1 : 0;
            break;
        case Sort::Modified:
            if ((left.modified == 0) != (right.modified == 0)) return left.modified != 0;
            cmp = left.modified < right.modified ? -1 : left.modified > right.modified ? 1 : 0;
            break;
        }
        return cmp == 0 ? left.rank < right.rank : descending ? cmp > 0 : cmp < 0;
    });

    std::vector<Row> ordered;
    ordered.reserve(rows.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        if (group != Group::None) {
            if (i == 0 || compare_groups(keys[i - 1], keys[i]) != 0) {
                ui::DateGroup header;
                header.first = static_cast<int>(i);
                header.label = keys[i].group_label.empty() ? unavailable : keys[i].group_label;
                groups.push_back(std::move(header));
            }
            ++groups.back().count;
        }
        ordered.push_back(std::move(rows[keys[i].index]));
    }
    rows = std::move(ordered);
}

} // namespace pulse::global_search
