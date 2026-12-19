// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "folder_view_prefs.h"
#include "../common/json_utils.h"
#include "../common/path_utils.h"
#include <algorithm>
#include <iterator>
#include <cmath>
#include <cwchar>
#include <span>
#include <type_traits>
#include <utility>

namespace pulse::app {
namespace {

std::wstring FolderKey(const std::wstring& path) {
    if (path.empty() || path.starts_with(L"pulse:")) return {};
    std::wstring key = path::StripExtendedPathPrefix(path);
    std::replace(key.begin(), key.end(), L'/', L'\\');
    // Accept only absolute filesystem paths; virtual views have separate rules.
    if (!(key.size() >= 3 && key[1] == L':' && key[2] == L'\\') &&
        !key.starts_with(L"\\\\")) return {};
    while (key.size() > 3 && key.back() == L'\\') key.pop_back();
    return key;
}

std::wstring ViewKey(const std::wstring& path) {
    if (path == L"pulse:recycle") return path;
    return FolderKey(path);
}

std::wstring SortKey(const std::wstring& path) {
    // This PC uses an empty navigation path; only its sort order is persisted.
    if (path.empty() || path == L"pulse:thispc") return L"pulse:thispc";
    return ViewKey(path);
}

std::wstring JsonKey(ui::ViewMode mode) {
    return std::wstring(L"folder_view_") + ui::ViewModeName(mode);
}

constexpr model::SortColumn kSortColumns[] = {
    model::SortColumn::Name, model::SortColumn::Mtime, model::SortColumn::Type,
    model::SortColumn::Size, model::SortColumn::Path
};

std::wstring SortJsonKey(model::SortColumn column, model::SortDirection direction) {
    constexpr const wchar_t* names[] = {L"name", L"mtime", L"type", L"size", L"path"};
    return std::wstring(L"folder_sort_") + names[static_cast<unsigned>(column)] +
        (direction == model::SortDirection::Desc ? L"_desc" : L"_asc");
}

std::wstring GroupJsonKey(ui::GroupMode mode, model::SortDirection direction) {
    constexpr const wchar_t* names[] = {L"auto", L"none", L"date", L"type", L"size"};
    return std::wstring(L"folder_group_") + names[static_cast<unsigned>(mode)] +
        (direction == model::SortDirection::Desc ? L"_desc" : L"_asc");
}

bool ValidColumns(const std::array<float, 4>& columns) {
    // Legacy ratios (0..1) remain valid automatic widths. Manual widths use
    // DIP in the current renderer; reject corrupt or unbounded persisted data.
    return std::all_of(columns.begin(), columns.end(), [](float v) {
        return std::isfinite(v) && v >= 0.0f && (v <= 1.0f || (v >= 24.0f && v <= 4096.0f));
    });
}

template <class Map>
std::optional<typename Map::mapped_type> Lookup(const Map& entries, const std::wstring& key) {
    const auto it = entries.find(key);
    return it == entries.end() ? std::nullopt : std::optional(it->second);
}

template <class Map>
bool Store(Map& entries, std::wstring key, const typename Map::mapped_type& value) {
    if (key.empty()) return false;
    const auto [it, inserted] = entries.try_emplace(std::move(key), value);
    if (inserted) return true;
    if (it->second == value) return false;
    it->second = value;
    return true;
}

bool ReadWidths(const json::Value& array, std::span<float> widths) {
    for (size_t i = 0; i < std::min(array.children.size(), widths.size()); ++i) {
        const auto& value = array.children[i];
        if (value.kind != json::Kind::Number) return false;
        wchar_t* end = nullptr;
        widths[i] = std::wcstof(value.text.c_str(), &end);
        if (end == value.text.c_str() || *end) return false;
    }
    return true;
}

void AppendWidths(std::wstring& out, std::span<const float> widths) {
    out += L",\"widths\":[";
    for (size_t i = 0; i < widths.size(); ++i) {
        if (i) out += L',';
        out += std::to_wstring(widths[i]);
    }
    out += L']';
}

} // namespace

bool FolderViewPrefs::PathLess::operator()(const std::wstring& a, const std::wstring& b) const {
    return CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()),
                                b.c_str(), static_cast<int>(b.size()), TRUE) == CSTR_LESS_THAN;
}

std::optional<ui::ViewMode> FolderViewPrefs::Find(const std::wstring& path) const {
    return Lookup(views_, ViewKey(path));
}

bool FolderViewPrefs::Set(const std::wstring& path, ui::ViewMode mode) {
    return static_cast<unsigned>(mode) < model::kViewModeCount && Store(views_, ViewKey(path), mode);
}

std::optional<FolderSortPrefs> FolderViewPrefs::FindSort(const std::wstring& path) const {
    return Lookup(sorts_, SortKey(path));
}

bool FolderViewPrefs::SetSort(const std::wstring& path, model::SortColumn column,
                              model::SortDirection direction, model::SecondarySort secondary) {
    if (static_cast<unsigned>(column) >= std::size(kSortColumns) ||
        (direction != model::SortDirection::Asc && direction != model::SortDirection::Desc)) return false;
    for (const auto& level : secondary.Levels()) if (level.column == column) return false;
    return Store(sorts_, SortKey(path), {column, direction, secondary});
}

std::optional<FolderGroupPrefs> FolderViewPrefs::FindGroup(const std::wstring& path) const {
    return Lookup(groups_, FolderKey(path));
}

bool FolderViewPrefs::SetGroup(const std::wstring& path, ui::GroupMode mode,
                               model::SortDirection direction) {
    if (static_cast<unsigned>(mode) > static_cast<unsigned>(ui::GroupMode::Size) ||
        (direction != model::SortDirection::Asc && direction != model::SortDirection::Desc)) return false;
    return Store(groups_, FolderKey(path), {mode, direction});
}

std::optional<std::array<float, 4>> FolderViewPrefs::FindColumns(const std::wstring& path) const {
    return Lookup(columns_, FolderKey(path));
}

bool FolderViewPrefs::SetColumns(const std::wstring& path, const std::array<float, 4>& columns) {
    return ValidColumns(columns) && Store(columns_, FolderKey(path), columns);
}

std::optional<model::DetailsColumnPrefs> FolderViewPrefs::FindColumnLayout(const std::wstring& path) const {
    return Lookup(column_layouts_, FolderKey(path));
}

bool FolderViewPrefs::SetColumnLayout(const std::wstring& path, const model::DetailsColumnPrefs& columns) {
    if (!model::ValidDetailsColumns(columns)) return false;
    if (!columns.configured) return column_layouts_.erase(FolderKey(path)) != 0;
    return Store(column_layouts_, FolderKey(path), columns);
}

void FolderViewPrefs::AppendJson(std::wstring& out) const {
    auto append_paths = [&](const std::wstring& key, const auto& entries, const auto& value) {
        out += L",\n  \"";
        out += key;
        out += L"\":[";
        bool first = true;
        for (const auto& [path, saved] : entries) {
            if constexpr (std::is_same_v<std::decay_t<decltype(saved)>, FolderSortPrefs>) {
                if (saved.column != value.column || saved.direction != value.direction) continue;
            } else if (saved != value) continue;
            if (!first) out += L',';
            first = false;
            json::AppendQuoted(path, out);
        }
        out += L']';
    };
    for (int i = 0; i < model::kViewModeCount; ++i) {
        const auto mode = ui::ViewModeFromIndex(i);
        append_paths(JsonKey(mode), views_, mode);
    }
    for (const auto column : kSortColumns) {
        for (const auto direction : {model::SortDirection::Asc, model::SortDirection::Desc})
            append_paths(SortJsonKey(column, direction), sorts_, FolderSortPrefs{column, direction});
    }
    for (unsigned i = 0; i <= static_cast<unsigned>(ui::GroupMode::Size); ++i) {
        const auto mode = static_cast<ui::GroupMode>(i);
        for (const auto direction : {model::SortDirection::Asc, model::SortDirection::Desc})
            append_paths(GroupJsonKey(mode, direction), groups_, FolderGroupPrefs{mode, direction});
    }
    out += L",\n  \"folder_secondary_sort\":[";
    bool first = true;
    for (const auto& [path, sort] : sorts_) {
        if (sort.secondary.Levels().empty()) continue;
        if (!first) out += L',';
        first = false;
        out += L"{\"path\":";
        json::AppendQuoted(path, out);
        out += L",\"levels\":[";
        bool first_level = true;
        for (const auto& level : sort.secondary.Levels()) {
            if (!first_level) out += L',';
            first_level = false;
            json::AppendQuoted(SortJsonKey(level.column, level.direction), out);
        }
        out += L"]}";
    }
    out += L"],\n  \"folder_columns\":[";
    first = true;
    for (const auto& [path, columns] : columns_) {
        if (!first) out += L',';
        first = false;
        out += L"{\"path\":";
        json::AppendQuoted(path, out);
        AppendWidths(out, columns);
        out += L'}';
    }
    out += L"],\n  \"folder_column_layouts\":[";
    first = true;
    for (const auto& [path, columns] : column_layouts_) {
        if (!first) out += L',';
        first = false;
        out += L"{\"path\":";
        json::AppendQuoted(path, out);
        out += L",\"order\":[";
        for (size_t i = 0; i < columns.order.size(); ++i) {
            if (i) out += L',';
            out += L'"';
            out += model::DetailsColumnToken(columns.order[i]);
            out += L'"';
        }
        out += L']';
        AppendWidths(out, columns.widths);
        if (columns.show_cloud_on_local) out += L",\"show_cloud_on_local\":true";
        out += L'}';
    }
    out += L']';
}

void FolderViewPrefs::ReadJson(const std::wstring& input) {
    ReadJson(json::Document(input));
}

void FolderViewPrefs::ReadJson(const json::Document& doc) {
    Clear();
    for (int i = 0; i < model::kViewModeCount; ++i) {
        const auto mode = ui::ViewModeFromIndex(i);
        for (const auto& path : json::ExtractStringArray(doc, JsonKey(mode)))
            Set(path, mode);
    }
    for (const auto column : kSortColumns) {
        for (const auto direction : {model::SortDirection::Asc, model::SortDirection::Desc}) {
            for (const auto& path : json::ExtractStringArray(doc, SortJsonKey(column, direction)))
                SetSort(path, column, direction);
        }
    }
    for (unsigned i = 0; i <= static_cast<unsigned>(ui::GroupMode::Size); ++i) {
        const auto mode = static_cast<ui::GroupMode>(i);
        for (const auto direction : {model::SortDirection::Asc, model::SortDirection::Desc})
            for (const auto& path : json::ExtractStringArray(doc, GroupJsonKey(mode, direction)))
                SetGroup(path, mode, direction);
    }
    const auto* secondary = doc.Find(L"folder_secondary_sort");
    if (secondary && secondary->kind == json::Kind::Array) {
        for (const auto& item : secondary->children) {
            const auto* path = item.Find(L"path");
            const auto* levels = item.Find(L"levels");
            if (!path || path->kind != json::Kind::String || !levels || levels->kind != json::Kind::Array ||
                levels->children.size() >= std::size(kSortColumns)) continue;
            auto sort = sorts_.find(SortKey(path->text));
            if (sort == sorts_.end()) continue;
            model::SecondarySort parsed;
            for (const auto& value : levels->children) {
                if (value.kind != json::Kind::String) break;
                for (const auto column : kSortColumns) {
                    for (const auto direction : {model::SortDirection::Asc, model::SortDirection::Desc})
                        if (value.text == SortJsonKey(column, direction))
                            parsed.Append(sort->second.column, {column, direction});
                }
            }
            if (parsed.Levels().size() == levels->children.size()) sort->second.secondary = parsed;
        }
    }
    const auto* stored_columns = doc.Find(L"folder_columns");
    if (stored_columns && stored_columns->kind == json::Kind::Array) {
        for (const auto& item : stored_columns->children) {
            const auto* path = item.Find(L"path");
            const auto* widths = item.Find(L"widths");
            if (!path || path->kind != json::Kind::String || !widths ||
                widths->kind != json::Kind::Array ||
                (widths->children.size() != 3 && widths->children.size() != 4)) continue;
            std::array<float, 4> columns{};
            if (ReadWidths(*widths, columns)) SetColumns(path->text, columns);
        }
    }
    const auto* layouts = doc.Find(L"folder_column_layouts");
    if (layouts && layouts->kind == json::Kind::Array) {
        for (const auto& item : layouts->children) {
            const auto* path = item.Find(L"path");
            const auto* order = item.Find(L"order");
            if (!path || path->kind != json::Kind::String || !order || order->kind != json::Kind::Array) continue;
            model::DetailsColumnPrefs columns;
            columns.configured = true;
            columns.show_cloud_on_local = json::Bool(item.Find(L"show_cloud_on_local"));
            for (const auto& value : order->children) {
                if (value.kind != json::Kind::String) continue;
                for (size_t i = 0; i < model::kDetailsColumnCount; ++i) {
                    const auto kind = static_cast<model::DetailsColumnKind>(i);
                    // Unknown future columns are ignored without disturbing known order.
                    if (value.text == model::DetailsColumnToken(kind)) columns.order.push_back(kind);
                }
            }
            if (const auto* widths = item.Find(L"widths"); widths && widths->kind == json::Kind::Array &&
                !ReadWidths(*widths, columns.widths)) continue;
            SetColumnLayout(path->text, columns);
        }
    }
}

} // namespace pulse::app
