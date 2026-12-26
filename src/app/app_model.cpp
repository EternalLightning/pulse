// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_model.cpp
#include "app_model.h"
#include "pane_projection_internal.h"
#include "../fs/pane_comparison.h"
#include "cloud_root_catalog.h"
#include "network_sidebar.h"
#include "search_query.h"
#include "../ui/date_groups.h"
#include "../ui/ui_renderer.h"
#include "shell_path.h"
#include "../common/json_utils.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../common/display_path.h"
#include "../common/known_folder_labels.h"
#include "../common/text_format.h"
#include "../model/file_visibility.h"
#include "../model/item_filter.h"
#include <commctrl.h>
#include <prsht.h>
#include <shlobj.h>
// GetUserNameExW (account display name for the OneDrive rows) lives in secur32.
#define SECURITY_WIN32 1
#include <security.h>
#include <algorithm>
#include <cstdio>
#include <cwctype>
#include <utility>
#include <set>
#include <unordered_map>

namespace pulse::app {

struct PaneProjection {
    struct Key {
        fs::SnapshotPtr snapshot;
        std::wstring path;
        std::wstring filter;
        bool show_hidden;
        bool show_protected;
        const PlacesCatalog* catalog;
        uint64_t tag_revision;
        model::DisplayAliasSnapshot aliases;
        ui::FileGrouping grouping;
        unsigned day;
        std::shared_ptr<const fs::PaneDifferences> differences;

        bool SameVisibility(const Key& other) const {
            return snapshot == other.snapshot && path == other.path && differences == other.differences &&
                show_hidden == other.show_hidden && show_protected == other.show_protected;
        }

        bool SameFilter(const Key& other) const {
            return SameVisibility(other) && filter == other.filter && catalog == other.catalog &&
                tag_revision == other.tag_revision && aliases == other.aliases;
        }

        bool operator==(const Key&) const = default;
    };

    struct Rows {
        std::shared_ptr<const ui::PaneViewModel::FilterMap> filtered;
        std::shared_ptr<const ui::PaneViewModel::FilterMap> grouped;
        std::shared_ptr<const ui::PaneViewModel::FilterMap> reverse;
        std::shared_ptr<const std::vector<ui::DateGroup>> groups;
    };

    explicit PaneProjection(Key value) : key(std::move(value)) {}
    const Key key;
    Rows rows;
    std::atomic_bool ready = false;
};

std::wstring NavigationReturnChildName(const std::wstring& from_path,
                                       const std::wstring& destination_path) {
    if (from_path.empty() || destination_path.empty() ||
        fs::IsVirtualPath(from_path) || fs::IsVirtualPath(destination_path)) {
        return {};
    }

    const std::wstring from = fs::NormalizePath(from_path);
    const std::wstring destination = fs::NormalizePath(destination_path);
    if (_wcsicmp(from.c_str(), destination.c_str()) == 0) return {};

    std::wstring child = from;
    for (;;) {
        const std::wstring parent = fs::ParentPath(child);
        if (_wcsicmp(parent.c_str(), child.c_str()) == 0) return {};
        if (_wcsicmp(parent.c_str(), destination.c_str()) == 0) {
            const size_t separator = child.find_last_of(L"\\/");
            return separator == std::wstring::npos ? child : child.substr(separator + 1);
        }
        child = parent;
    }
}

// ---------------------------------------------------------------------------
// Tab / Pane / SplitContainer
// ---------------------------------------------------------------------------
namespace {
bool IsSearchPath(const std::wstring& path) {
    std::wstring kind;
    return ParsePulsePath(path, &kind, nullptr) && kind == L"search";
}

std::optional<std::wstring> CurrentSearchOrigin(const Tab& tab) {
    return IsSearchPath(tab.current_path) && tab.search_origin_valid
        ? std::optional<std::wstring>(tab.search_origin_path) : std::nullopt;
}

Tab::HistoryEntry CurrentHistoryEntry(const Tab& tab) {
    return {tab.current_path, CurrentSearchOrigin(tab), Tab::NavigationViewport{tab.scroll_x, tab.scroll_y}};
}

void RestoreHistoryEntry(Tab& tab, Tab::HistoryEntry entry) {
    tab.current_path = std::move(entry.path);
    tab.file_groups.Reset();
    tab.search_origin_valid = IsSearchPath(tab.current_path) && entry.search_origin.has_value();
    tab.search_origin_path = tab.search_origin_valid ? std::move(*entry.search_origin) : std::wstring{};
    tab.pending_history_viewport = entry.viewport;
    tab.scroll_x = entry.viewport ? entry.viewport->x : 0.0f;
    tab.scroll_y = entry.viewport ? entry.viewport->y : 0.0f;
}
}

static std::wstring ListingErrorText(DWORD error) {
    const LANGID language = l10n::effective_language() == l10n::Language::ZhCN
        ? MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED)
        : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
    return format::FileOperationErrorText(HRESULT_FROM_WIN32(error), language);
}

fs::PathError Tab::ListingErrorKind() const {
    if (!listing_failed) return fs::PathError::None;
    if (current_path.empty() || fs::IsVirtualPath(current_path)) return fs::PathError::Provider;
    if ((listing_error_code == ERROR_TIMEOUT || listing_error_code == ERROR_SEM_TIMEOUT) &&
        !fs::IsUncPath(current_path)) return fs::PathError::Provider;
    return fs::ClassifyPathError(listing_error_code);
}

void Tab::SetListingFailure(DWORD error, bool from_probe) {
    listing_failed = true;
    listing_error_code = error ? error : ERROR_GEN_FAILURE;
    listing_error_path = current_path;
    listing_probe_failure = from_probe;
    net_readonly = fs::IsUncPath(current_path);
    const bool offline = ListingErrorKind() == fs::PathError::Offline;
    SetBannerTitle(offline ? BannerType::Offline : BannerType::Other,
        l10n::Get(offline ? l10n::StringId::Offline : l10n::StringId::CannotOpen));
    banner_message = ListingErrorText(listing_error_code);
    if (snapshot && net_readonly)
        banner_message += L" (" + l10n::Get(l10n::StringId::CachedReadOnly) + L")";
}

void Tab::ClearListingFailure() {
    listing_failed = false;
    listing_error_code = ERROR_SUCCESS;
    listing_error_path.clear();
    listing_probe_failure = false;
}

std::wstring Tab::ListingFailureDetails() const {
    if (!listing_failed || listing_error_path != current_path || current_path.empty() ||
        fs::IsVirtualPath(current_path)) return {};
    std::wstring details = path::StripExtendedPathPrefix(listing_error_path);
    const auto error = ListingErrorText(listing_error_code);
    if (!banner_message.empty()) details += L"\r\n" + banner_message;
    if (banner_message.find(error) == std::wstring::npos) details += L"\r\n" + error;
    return details;
}

bool Tab::NavigateTo(const std::wstring& path, ui::SurfaceMotion motion) {
    if (fs::IsVirtualPath(path) || fs::IsVirtualPath(current_path)) {
        // Archive member names and search queries retain their case-sensitive identity.
        if (path == current_path) return false;
    } else if (SameShellPath(fs::NormalizePath(path), fs::NormalizePath(current_path))) {
        return false;
    }
    ClearEntryRenameHints();
    navigation_motion = motion;
    ++navigation_revision;
    ++view_generation;
    back_stack.push(CurrentHistoryEntry(*this));
    forward_stack = {};
    pending_history_viewport.reset();
    if (IsSearchPath(path) && !IsSearchPath(current_path)) {
        search_origin_path = current_path;
        search_origin_valid = true;
    } else if (!IsSearchPath(path)) {
        search_origin_path.clear();
        search_origin_valid = false;
    }
    current_path = path;
    file_groups.Reset();
    ClearSelection();
    scroll_y = 0.0f;
    scroll_x = 0.0f;
    filter_text.clear();
    virtual_title.clear();
    ClearBanner();
    ClearListingFailure();
    net_readonly = false;
    git_root.clear();
    git_statuses.reset();
    git_status_refresh.reset();
    cache_unix = 0;
    loading = true;
    return true;
}

fs::DirEntry Tab::EntryAt(size_t index) const {
    if(content_results) {
        if(const auto it=content_action_rows.find(index); it!=content_action_rows.end()) return it->second.entry;
        index::ContentResultStore::Row row;
        if(content_results->Get(index,row)) return row.entry;
        fs::DirEntry pending; pending.change_record_only=true; return pending;
    }
    return snapshot && index<snapshot->size() ? (*snapshot)[index] : fs::DirEntry{};
}

void Tab::ClearEntryRenameHints() {
    held_renames.clear();
}

void Tab::HoldEntryRename(const std::wstring& old_name, const std::wstring& new_name) {
    if (current_path.empty() || fs::IsVirtualPath(current_path) || !archive_file.empty() ||
        old_name.empty() || new_name.empty() ||
        (!FlatView() && (old_name.find_first_of(L"\\/") != std::wstring::npos ||
                       new_name.find_first_of(L"\\/") != std::wstring::npos))) return;
    held_renames.push_back({ old_name, new_name });
}

void Tab::PrepareEntryRefresh(bool explicit_refresh) {
    if (current_path.empty() || fs::IsVirtualPath(current_path) || !archive_file.empty()) {
        ClearEntryRenameHints();
        return;
    }
    if (explicit_refresh && SelectedCount() > 0) pending_ensure_selection_visible = true;
}

fs::SnapshotPtr Tab::PrepareEntrySnapshot(fs::SnapshotPtr fresh,
                                         std::vector<std::wstring>& selected_names,
                                         std::wstring& focus_name) {
    const bool ordinary = !current_path.empty() && !fs::IsVirtualPath(current_path) &&
                          archive_file.empty();
    if (ordinary && fresh) FollowEntryRenames(held_renames, *fresh, selected_names, focus_name, FlatView());
    if (ordinary && fresh) PruneEntryRenames(held_renames, *fresh, FlatView());
    else held_renames.clear();
    return fresh;
}

void Tab::SetSnapshot(fs::SnapshotPtr value) {
    if (!value) snapshot_provisional = false;
    if (value != snapshot) {
        comparison.reset();
        differences_only = false;
    }
    snapshot = std::move(value);
    selection_size_cache.revision = UINT64_MAX;
    view_cache_snapshot.reset();
    view_cache_places = nullptr;
    view_cache_places_revision = 0;
    view_projection.reset();
    pending_view_projection.reset();
    projection_reveal_selection.reset();
    view_tag_dots.reset();
    snapshot_path = snapshot ? current_path : L"";
    if(content_results) { directory_count=0; file_count=content_results->Count(); return; }
    if (all_selected && !ShowsEveryEntry()) MaterializeSelection();
    std::erase_if(selected, [&](int i) { return !EntryVisible(i); });
    if (selected_index >= 0 && !EntryVisible(selected_index)) {
        selected_index = selected.empty() ? -1 : *selected.begin();
        selection_anchor = selected_index;
    }
    directory_count = 0;
    file_count = 0;
    if (!snapshot) return;

    for (const auto& entry : *snapshot) {
        if (!AllowsAttributes(entry.attrs) || !AllowsAttributes(entry.ancestor_visibility)) continue;
        if (entry.is_dir) ++directory_count;
        else ++file_count;
    }
}

bool Tab::WaitingForFileGroupProjection() const {
    return snapshot && !content_results && file_groups.HasCollapsedGroups() &&
        EffectiveViewMode() == ui::ViewMode::Details &&
        (!view_projection || view_projection->key.snapshot != snapshot ||
            view_projection->key.path != current_path || view_projection->key.filter != filter_text);
}

bool Tab::EntryVisible(int index) const {
    if(index < 0 || static_cast<size_t>(index) >= EntryCount()) return false;
    if(content_results) return true;
    if (differences_only && (!comparison || !comparison->Include(static_cast<size_t>(index)))) return false;
    if (file_groups.HasCollapsedGroups() && EffectiveViewMode() == ui::ViewMode::Details) {
        if (WaitingForFileGroupProjection()) return false;
        const auto& rows = view_projection->rows;
        const auto layout = file_groups.Positions(rows.groups);
        if (layout && (!rows.reverse || layout->ToVisibleRow(*rows.groups, (*rows.reverse)[index]) < 0))
            return false;
    }
    const auto& entry = (*snapshot)[static_cast<size_t>(index)];
    return AllowsAttributes(entry.attrs) && AllowsAttributes(entry.ancestor_visibility);
}

bool Tab::AllowsAttributes(DWORD attrs) const {
    // Recycle Bin lists payloads whose hidden attributes belong to Windows.
    if (current_path.starts_with(L"pulse:recycle")) return true;
    return model::FileVisibility{show_hidden_files, show_protected_os_files}.Includes(attrs);
}

void Tab::SetShowHiddenFiles(bool show) {
    if (show_hidden_files == show) return;
    show_hidden_files = show;
    ClearSelection();
    SetSnapshot(snapshot);
    scroll_y = 0.0f;
    ++view_generation;
}

void Tab::SetShowProtectedOsFiles(bool show) {
    if (show_protected_os_files == show) return;
    show_protected_os_files = show;
    ClearSelection();
    SetSnapshot(snapshot);
    scroll_y = 0.0f;
    ++view_generation;
}

void Tab::ClearSelection() {
    ++selection_revision;
    selected_index = -1;
    selection_anchor = -1;
    all_selected = false;
    selected.clear();
}

void Tab::PruneFileGroupSelection() {
    if (!file_groups.HasCollapsedGroups() || !SelectedCount()) return;
    ++selection_revision;
    MaterializeSelection();
    std::erase_if(selected, [&](int index) { return !EntryVisible(index); });
    if (!selected.contains(selected_index)) selected_index = selected.empty() ? -1 : *selected.begin();
    if (!selected.contains(selection_anchor)) selection_anchor = selected_index;
}

int Tab::CountBound() const {
    if (search_retaining_results) return 0;
    return static_cast<int>(std::min(EntryCount(),static_cast<size_t>(INT_MAX)));
}

void Tab::MaterializeSelection() {
    if (!all_selected) return;
    all_selected = false;
    selected.clear();
    const int n = CountBound();
    selected.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) if (EntryVisible(i)) selected.insert(i);
}

void Tab::SelectOnly(int index) {
    ++selection_revision;
    selected.clear();
    all_selected = false;
    const int n = CountBound();
    if (index < 0 || index >= n || !EntryVisible(index)) {
        selected_index = -1;
        selection_anchor = -1;
        return;
    }
    selected.insert(index);
    selected_index = index;
    selection_anchor = index;
}

void Tab::ToggleSelect(int index) {
    ++selection_revision;
    const int n = CountBound();
    if (index < 0 || index >= n || !EntryVisible(index)) return;
    MaterializeSelection();
    if (selected.contains(index)) {
        selected.erase(index);
        if (selected_index == index)
            selected_index = selected.empty() ? -1 : *selected.begin();
    } else {
        selected.insert(index);
        selected_index = index;
        if (selection_anchor < 0) selection_anchor = index;
    }
}

void Tab::SelectRange(int from, int to) {
    ++selection_revision;
    const int n = CountBound();
    if (n <= 0) {
        ClearSelection();
        return;
    }
    from = std::clamp(from, 0, n - 1);
    to = std::clamp(to, 0, n - 1);
    all_selected = false;
    selected.clear();
    if (!content_results && EffectiveViewMode() == ui::ViewMode::Details && view_projection &&
        view_projection->key.snapshot == snapshot && view_projection->key.path == current_path &&
        view_projection->key.show_hidden == show_hidden_files &&
        view_projection->key.show_protected == show_protected_os_files && view_projection->rows.reverse) {
        const auto& rows = view_projection->rows;
        int first = (*rows.reverse)[static_cast<size_t>(from)];
        const int last = (*rows.reverse)[static_cast<size_t>(to)];
        if (last >= 0) {
            if (first < 0) first = last;
            for (int row = std::min(first, last); row <= std::max(first, last); ++row) {
                const int index = (*rows.grouped)[static_cast<size_t>(row)];
                if (EntryVisible(index)) selected.insert(index);
            }
            selected_index = to;
            if (selection_anchor < 0) selection_anchor = from;
            return;
        }
    }
    const int lo = std::min(from, to);
    const int hi = std::max(from, to);
    selected.reserve(static_cast<size_t>(hi - lo + 1));
    for (int i = lo; i <= hi; ++i) if (EntryVisible(i)) selected.insert(i);
    selected_index = to;
    if (selection_anchor < 0) selection_anchor = from;
}

void Tab::SelectAll() {
    ++selection_revision;
    if (!content_results && (!ShowsEveryEntry() || file_groups.HasCollapsedGroups())) {
        std::vector<int> visible;
        for (int i = 0; i < CountBound(); ++i) if (EntryVisible(i)) visible.push_back(i);
        SelectIndices(visible);
        return;
    }
    const int n = CountBound();
    if (n <= 0) {
        ClearSelection();
        return;
    }
    selected.clear();
    all_selected = true;
    if (selected_index < 0 || selected_index >= n) selected_index = 0;
    if (selection_anchor < 0) selection_anchor = selected_index;
}

void Tab::SelectIndices(const std::vector<int>& indices) {
    ++selection_revision;
    const int n = CountBound();
    if (n <= 0 || indices.empty()) {
        ClearSelection();
        return;
    }
    selected.clear();
    all_selected = false;
    // Ctrl+A supplies source indices in order. Verify coverage before growing
    // the hash table, since other callers can pass duplicates or hidden rows.
    if (indices.size() == static_cast<size_t>(n)) {
        int i = 0;
        while (i < n && indices[i] == i && EntryVisible(i)) ++i;
        if (i == n) {
            all_selected = true;
            selected_index = selection_anchor = 0;
            return;
        }
    }
    selected.reserve(indices.size());
    int focus = -1;
    for (int index : indices) {
        if (index < 0 || index >= n || !EntryVisible(index)) continue;
        if (selected.insert(index).second && focus < 0) focus = index;
    }
    if (selected.empty()) {
        selected_index = -1;
        selection_anchor = -1;
        return;
    }
    if (static_cast<int>(selected.size()) == n) {
        all_selected = true;
        selected.clear();
    }
    selected_index = focus;
    selection_anchor = focus;
}

void Tab::InvertIndices(const std::vector<int>& universe) {
    ++selection_revision;
    const int n = CountBound();
    if (n <= 0) {
        ClearSelection();
        return;
    }
    if (universe.empty()) return;
    MaterializeSelection();
    std::unordered_set<int> uni;
    uni.reserve(universe.size());
    for (int index : universe) {
        if (index >= 0 && index < n && EntryVisible(index)) uni.insert(index);
    }
    if (uni.empty()) return;
    std::unordered_set<int> next;
    next.reserve(selected.size() + uni.size());
    for (int index : selected) {
        if (!uni.contains(index)) next.insert(index);
    }
    for (int index : uni) {
        if (!selected.contains(index)) next.insert(index);
    }
    selected = std::move(next);
    all_selected = static_cast<int>(selected.size()) == n;
    if (all_selected) selected.clear();
    if (all_selected) {
        if (selected_index < 0 || selected_index >= n) selected_index = 0;
        if (selection_anchor < 0) selection_anchor = selected_index;
        return;
    }
    if (selected.empty()) {
        selected_index = -1;
        selection_anchor = -1;
        return;
    }
    if (selected_index < 0 || !IsSelected(selected_index)) {
        selected_index = *selected.begin();
        selection_anchor = selected_index;
    }
}

void Tab::MoveFocus(int index, bool extend) {
    const int n = CountBound();
    if (n <= 0) {
        ClearSelection();
        return;
    }
    index = std::clamp(index, 0, n - 1);
    if (extend) {
        if (selection_anchor < 0)
            selection_anchor = selected_index >= 0 ? selected_index : index;
        SelectRange(selection_anchor, index);
    } else {
        SelectOnly(index);
    }
}

bool Tab::IsSelected(int index) const {
    if (index < 0 || index >= CountBound() || !EntryVisible(index)) return false;
    if (all_selected) return true;
    return selected.contains(index);
}

int Tab::SelectedCount() const {
    if (all_selected) return CountBound();
    return static_cast<int>(selected.size());
}

std::vector<int> Tab::SelectedIndices() const {
    const int n = CountBound();
    std::vector<int> out;
    if (all_selected) {
        out.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) if (EntryVisible(i)) out.push_back(i);
        return out;
    }
    out.assign(selected.begin(), selected.end());
    if (file_groups.HasCollapsedGroups())
        std::erase_if(out, [&](int index) { return !EntryVisible(index); });
    std::sort(out.begin(), out.end());
    return out;
}

void Tab::SelectionSizeSummary(uint64_t* bytes, int* files, int* folders) const {
    auto& c = selection_size_cache;
    const int count = SelectedCount();
    const size_t entries = EntryCount();
    const bool parent_is_drive_root = path::IsDriveRootPath(current_path) && !current_path.ends_with(L"/");
    if (c.revision != selection_revision || c.snapshot != snapshot.get() ||
        c.entry_count != entries || c.selected_count != count || c.parent_is_drive_root != parent_is_drive_root) {
        c.revision = selection_revision;
        c.snapshot = snapshot.get();
        c.entry_count = entries;
        c.selected_count = count;
        c.bytes = 0;
        c.files = 0;
        c.folders = 0;
        c.has_drive_root = false;
        c.parent_is_drive_root = parent_is_drive_root;
        if (snapshot && !content_results) {
            const auto add = [&](int index) {
                if (index < 0 || static_cast<size_t>(index) >= snapshot->size()) return;
                const fs::DirEntry& entry = (*snapshot)[static_cast<size_t>(index)];
                if (entry.change_record_only) return;
                c.has_drive_root |= !entry.full_path.empty()
                    ? path::IsDriveRootPath(entry.full_path)
                    : entry.name.empty() && parent_is_drive_root;
                if (entry.is_dir) ++c.folders;
                else { ++c.files; c.bytes += entry.size; }
            };
            if (all_selected) {
                for (int i = 0; i < CountBound(); ++i) if (EntryVisible(i)) add(i);
            } else {
                for (int index : selected) add(index);
            }
        }
    }
    if (bytes) *bytes = c.bytes;
    if (files) *files = c.files;
    if (folders) *folders = c.folders;
}

bool Tab::SnapshotSelectionHasDriveRoot() const {
    SelectionSizeSummary(nullptr, nullptr, nullptr);
    return selection_size_cache.has_drive_root;
}

void Tab::RemapSelection(const std::vector<std::wstring>& names, const std::wstring& focus_name) {
    ClearSelection();
    const int n = CountBound();
    if (n <= 0 || names.empty()) {
        if (n > 0) SelectOnly(0);
        return;
    }
    std::unordered_set<std::wstring> want(names.begin(), names.end());
    for (int i = 0; i < n; ++i) {
        if (!EntryVisible(i)) continue;
        const auto entry = EntryAt(static_cast<size_t>(i));
        const auto& key = ListingKey(entry);
        if (!want.contains(key)) continue;
        selected.insert(i);
        if (key == focus_name) selected_index = i;
    }
    if (selected.empty()) {
        if (!FlatView()) SelectOnly(0);
        return;
    }
    if (selected_index < 0) selected_index = *selected.begin();
    selection_anchor = selected_index;
    if (static_cast<int>(selected.size()) == n) {
        all_selected = true;
        selected.clear();
    }
}

std::wstring Tab::GoBack() {
    if (back_stack.empty()) return current_path;
    navigation_motion = ui::SurfaceMotion::Backward;
    ++navigation_revision;
    ClearEntryRenameHints();
    forward_stack.push(CurrentHistoryEntry(*this));
    ++view_generation;
    auto entry = std::move(back_stack.top());
    back_stack.pop();
    ClearSelection();
    RestoreHistoryEntry(*this, std::move(entry));
    ClearListingFailure();
    filter_text.clear();
    virtual_title.clear();
    loading = true;
    return current_path;
}

std::wstring Tab::GoForward() {
    if (forward_stack.empty()) return current_path;
    navigation_motion = ui::SurfaceMotion::Forward;
    ++navigation_revision;
    ClearEntryRenameHints();
    back_stack.push(CurrentHistoryEntry(*this));
    ++view_generation;
    auto entry = std::move(forward_stack.top());
    forward_stack.pop();
    ClearSelection();
    RestoreHistoryEntry(*this, std::move(entry));
    ClearListingFailure();
    filter_text.clear();
    virtual_title.clear();
    loading = true;
    return current_path;
}

std::wstring Tab::GoUp() {
    std::wstring parent = fs::ParentPath(current_path);
    if (parent == current_path) return current_path;
    NavigateTo(parent, ui::SurfaceMotion::Backward);
    return current_path;
}

void Tab::ClearArchiveView() {
    if (archive_cancel) archive_cancel->store(true);
    archive_cancel.reset();
    archive_listing.reset();
    archive_file.clear();
    archive_prefix.clear();
    archive_password.clear();
    archive_encrypted.clear();
}

Pane::~Pane() {
    if (view.archive_cancel) view.archive_cancel->store(true);
}

void Pane::NewTab(const std::wstring& path, const Tab* list_source) {
    const auto& source = list_source ? *list_source : view;
    Tab next{};
    next.current_path = fs::NormalizePath(path);
    next.loading = true;
    next.view_mode = source.view_mode;
    next.details_column_dividers = source.details_column_dividers;
    next.details_columns = source.details_columns;
    next.search_column_dividers = source.search_column_dividers;
    next.column_layout = view.column_layout;
    next.column_widths_dip = std::move(view.column_widths_dip);
    view.ClearArchiveView();
    view = std::move(next);
}

Pane* LayoutTab::FocusedPane() {
    if (panes.empty()) return nullptr;
    size_t i = focused_index < 0 ? 0 : static_cast<size_t>(focused_index);
    if (i >= panes.size()) i = panes.size() - 1;
    return panes[i].get();
}

const Pane* LayoutTab::FocusedPane() const {
    if (panes.empty()) return nullptr;
    size_t i = focused_index < 0 ? 0 : static_cast<size_t>(focused_index);
    if (i >= panes.size()) i = panes.size() - 1;
    return panes[i].get();
}

Tab* LayoutTab::ActiveFolder() {
    Pane* pane = FocusedPane();
    return pane ? pane->ActiveTab() : nullptr;
}

const Tab* LayoutTab::ActiveFolder() const {
    const Pane* pane = FocusedPane();
    return pane ? pane->ActiveTab() : nullptr;
}

std::unique_ptr<LayoutTab> MakeSingleLayoutTab(const std::wstring& path, const Tab* source) {
    auto tab = std::make_unique<LayoutTab>();
    auto pane = std::make_unique<Pane>();
    pane->focused = true;
    pane->NewTab(path, source);
    if (source) {
        pane->view.column_layout = source->column_layout;
        pane->view.column_widths_dip = source->column_widths_dip;
    }
    tab->panes.push_back(std::move(pane));
    tab->root = SplitContainer::CreateLeaf(tab->panes[0].get());
    tab->layout = LayoutPreset::Single;
    tab->focused_index = 0;
    return tab;
}

std::vector<Pane*> RebuildLayoutRoot(LayoutTab& tab) {
    const size_t n = std::min(tab.panes.size(), LayoutPresetCount(tab.layout));
    std::vector<Pane*> used;
    used.reserve(n);
    for (size_t i = 0; i < n; ++i) used.push_back(tab.panes[i].get());
    tab.root = used.empty() ? nullptr : MakePresetTree(tab.layout, used);
    return used;
}

std::vector<Pane*> WindowTabs::VisiblePanes() const {
    std::vector<Pane*> visible;
    const auto* layout = Active();
    if (!layout) return visible;
    visible.reserve(layout->panes.size());
    if (layout->root) layout->root->CollectPanes(visible);
    else for (const auto& pane : layout->panes) if (pane) visible.push_back(pane.get());
    return visible;
}

void WindowTabs::EnsureDefault() {
    if (!items.empty()) return;
    auto tab = std::make_unique<LayoutTab>();
    auto pane = std::make_unique<Pane>();
    pane->focused = true;
    tab->panes.push_back(std::move(pane));
    tab->root = SplitContainer::CreateLeaf(tab->panes[0].get());
    items.push_back(std::move(tab));
    active = 0;
}

LayoutTab& WindowTabs::NewTab(const std::wstring& path) {
    return NewTabAt(items.size(), path);
}

LayoutTab& WindowTabs::NewTabAt(size_t index, const std::wstring& path) {
    const Tab* source = Active() ? Active()->ActiveFolder() : nullptr;
    auto tab = MakeSingleLayoutTab(path, source);
    size_t first_unpinned = 0;
    while (first_unpinned < items.size() && items[first_unpinned]->pinned)
        ++first_unpinned;
    index = std::clamp(index, first_unpinned, items.size());
    auto it = items.insert(items.begin() + static_cast<ptrdiff_t>(index), std::move(tab));
    active = index;
    return **it;
}

bool WindowTabs::CloseTab(size_t idx, bool confirm) {
    if (idx >= items.size() || items.size() <= 1 || items[idx]->pinned) return false;
    auto* closing = items[idx].get();
    if (confirm && confirm_close) {
        if (!confirm_close(*closing)) return false;
        const auto current = std::find_if(items.begin(), items.end(),
            [closing](const auto& item) { return item.get() == closing; });
        if (current == items.end() || items.size() <= 1 || (*current)->pinned) return false;
        idx = static_cast<size_t>(current - items.begin());
    }
    if (before_close) before_close(*items[idx]);
    items.erase(items.begin() + static_cast<ptrdiff_t>(idx));
    if (active >= items.size()) active = items.size() - 1;
    else if (idx < active) --active;
    return true;
}

void WindowTabs::SwitchTab(size_t idx) {
    if (idx < items.size()) active = idx;
}

void WindowTabs::MoveTab(size_t from, size_t to) {
    if (from >= items.size() || to >= items.size() || from == to) return;

    auto moved = std::move(items[from]);
    items.erase(items.begin() + static_cast<std::ptrdiff_t>(from));
    items.insert(items.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));

    if (active == from) {
        active = to;
    } else if (from < active && active <= to) {
        --active;
    } else if (to <= active && active < from) {
        ++active;
    }
}

std::unique_ptr<SplitContainer> SplitContainer::CreateLeaf(Pane* pane) {
    auto node = std::make_unique<SplitContainer>();
    node->is_leaf = true;
    node->pane = pane;
    return node;
}

std::unique_ptr<SplitContainer> SplitContainer::Join(SplitOrientation orient, float ratio,
                                                     std::unique_ptr<SplitContainer> first,
                                                     std::unique_ptr<SplitContainer> second) {
    auto parent = std::make_unique<SplitContainer>();
    parent->is_leaf = false;
    parent->orientation = orient;
    parent->ratio = ratio;
    parent->first = std::move(first);
    parent->second = std::move(second);
    return parent;
}

void SplitContainer::CollectPanes(std::vector<Pane*>& out) const {
    ForEachPane([&](Pane& item) { out.push_back(&item); });
}

size_t LayoutPresetCount(LayoutPreset preset) {
    switch (preset) {
    case LayoutPreset::Single: return 1;
    case LayoutPreset::TwoVertical:
    case LayoutPreset::TwoHorizontal: return 2;
    case LayoutPreset::Three: return 3;
    case LayoutPreset::FourGrid: return 4;
    }
    return 1;
}

std::unique_ptr<SplitContainer> MakePresetTree(LayoutPreset preset,
                                               const std::vector<Pane*>& panes) {
    auto leaf = [](Pane* p) { return SplitContainer::CreateLeaf(p); };
    const size_t n = LayoutPresetCount(preset);
    if (panes.size() < n || panes.empty()) return leaf(panes.empty() ? nullptr : panes[0]);
    switch (preset) {
    case LayoutPreset::TwoVertical:
        return SplitContainer::Join(SplitOrientation::Vertical, 0.5f,
                                    leaf(panes[0]), leaf(panes[1]));
    case LayoutPreset::TwoHorizontal:
        return SplitContainer::Join(SplitOrientation::Horizontal, 0.5f,
                                    leaf(panes[0]), leaf(panes[1]));
    case LayoutPreset::Three:
        return SplitContainer::Join(SplitOrientation::Vertical, 0.5f, leaf(panes[0]),
            SplitContainer::Join(SplitOrientation::Horizontal, 0.5f,
                                 leaf(panes[1]), leaf(panes[2])));
    case LayoutPreset::FourGrid:
        return SplitContainer::Join(SplitOrientation::Horizontal, 0.5f,
            SplitContainer::Join(SplitOrientation::Vertical, 0.5f, leaf(panes[0]), leaf(panes[1])),
            SplitContainer::Join(SplitOrientation::Vertical, 0.5f, leaf(panes[2]), leaf(panes[3])));
    case LayoutPreset::Single:
    default:
        return leaf(panes[0]);
    }
}

float ClampSplitRatio(float ratio, const D2D1_RECT_F& bounds, SplitOrientation orientation,
                      float gap) {
    const float g = std::max(0.0f, gap);
    const float span = (orientation == SplitOrientation::Vertical)
        ? std::max(0.0f, bounds.right - bounds.left - g)
        : std::max(0.0f, bounds.bottom - bounds.top - g);
    const float minPx = std::min(std::max(80.0f, g * 20.0f), span * 0.35f);
    float lo = span > 1.0f ? std::clamp(minPx / span, 0.08f, 0.45f) : 0.12f;
    float hi = 1.0f - lo;
    if (lo >= hi) {
        lo = 0.12f;
        hi = 0.88f;
    }
    return std::clamp(ratio, lo, hi);
}

void ApplySplitRatio(SplitContainer& node, const D2D1_RECT_F& parent_bounds, float gap,
                     float pointer_x, float pointer_y) {
    const float g = std::max(0.0f, gap);
    const bool vertical = node.orientation == SplitOrientation::Vertical;
    const float span = vertical
        ? std::max(1.0f, parent_bounds.right - parent_bounds.left - g)
        : std::max(1.0f, parent_bounds.bottom - parent_bounds.top - g);
    const float origin = vertical ? parent_bounds.left : parent_bounds.top;
    const float pointer = vertical ? pointer_x : pointer_y;
    node.ratio = ClampSplitRatio((pointer - origin - g * 0.5f) / span,
                                 parent_bounds, node.orientation, gap);
}

void CollectSplitRatios(const SplitContainer& node, std::vector<float>& out) {
    if (node.is_leaf) return;
    out.push_back(node.ratio);
    if (node.first) CollectSplitRatios(*node.first, out);
    if (node.second) CollectSplitRatios(*node.second, out);
}

static void ApplySplitRatiosAt(SplitContainer& node, const std::vector<float>& ratios,
                               size_t& index) {
    if (node.is_leaf) return;
    if (index < ratios.size()) node.ratio = ratios[index++];
    if (node.first) ApplySplitRatiosAt(*node.first, ratios, index);
    if (node.second) ApplySplitRatiosAt(*node.second, ratios, index);
}

void ApplySplitRatios(SplitContainer& node, const std::vector<float>& ratios) {
    size_t index = 0;
    ApplySplitRatiosAt(node, ratios, index);
}

void LayoutSplitTree(const SplitContainer& node, const D2D1_RECT_F& bounds, float gap,
                     std::vector<std::pair<Pane*, D2D1_RECT_F>>& out,
                     std::vector<SplitterLayout>* splitters) {
    if (node.is_leaf) {
        if (node.pane) out.push_back({node.pane, bounds});
        return;
    }
    const float g = std::max(0.0f, gap);
    // Keep the ordinary splitter at the centre of the comparison card. Inset
    // its parent for both layout and drag, leaving the minimum pane width intact.
    auto parent = bounds;
    if (node.orientation == SplitOrientation::Vertical && node.first && node.second &&
        node.first->pane && node.second->pane &&
        node.first->pane->view.comparison && node.second->pane->view.comparison) {
        const float scale = g / 8.0f;
        const float width = bounds.right - bounds.left;
        const float full = (l10n::effective_language() == l10n::Language::ZhCN ? 132.0f : 180.0f) * scale;
        const float strip = std::min({full, width * 0.23f,
            std::max(48.0f * scale, width - 360.0f * scale)});
        const float inset = std::max(0.0f, std::round((strip - g) * 0.5f));
        parent.left += inset;
        parent.right -= inset;
    }
    const float span = (node.orientation == SplitOrientation::Vertical)
        ? std::max(0.0f, parent.right - parent.left - g)
        : std::max(0.0f, bounds.bottom - bounds.top - g);
    const float ratio = ClampSplitRatio(node.ratio, parent, node.orientation, gap);
    D2D1_RECT_F a = bounds;
    D2D1_RECT_F b = bounds;
    D2D1_RECT_F hit = bounds;
    if (node.orientation == SplitOrientation::Vertical) {
        const float mid = bounds.left + span * ratio;
        a.right = mid;
        b.left = parent.left + span * ratio + (bounds.right - parent.right) + g;
        const float hitHalf = std::max(g, 8.0f) * 0.5f;
        const float center = (a.right + b.left) * 0.5f;
        hit.left = center - hitHalf;
        hit.right = center + hitHalf;
    } else {
        const float mid = bounds.top + span * ratio;
        a.bottom = mid;
        b.top = mid + g;
        const float hitHalf = std::max(g, 8.0f) * 0.5f;
        const float center = mid + g * 0.5f;
        hit.top = center - hitHalf;
        hit.bottom = center + hitHalf;
    }
    if (splitters) {
        SplitterLayout slot;
        slot.node = const_cast<SplitContainer*>(&node);
        slot.hit_rect = hit;
        slot.parent_bounds = parent;
        slot.orientation = node.orientation;
        splitters->push_back(slot);
    }
    if (node.first) LayoutSplitTree(*node.first, a, gap, out, splitters);
    if (node.second) LayoutSplitTree(*node.second, b, gap, out, splitters);
}

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
std::wstring FindGitRoot(const std::wstring& path) {
    if (path.empty() || fs::IsVirtualPath(path)) return {};
    auto directory = fs::NormalizePath(path);
    for (int depth = 0; depth < 12 && !directory.empty(); ++depth) {
        auto metadata = directory;
        if (!metadata.ends_with(L'\\')) metadata += L'\\';
        metadata += L".git";
        if (pulse::path::Exists(metadata)) return pulse::path::StripExtendedPathPrefix(directory);
        auto parent = fs::ParentPath(directory);
        if (parent == directory) break;
        directory = std::move(parent);
    }
    return {};
}

std::wstring TabTitle(const std::wstring& path) {
    if (path.empty()) return l10n::Get(l10n::StringId::ThisPc);
    std::wstring kind, rest;
    if (ParsePulsePath(path, &kind, &rest)) {
        if (kind == L"home") return l10n::Get(l10n::StringId::Home);
        if (kind == L"settings") return l10n::Get(l10n::StringId::Settings);
        if (kind == L"starred") return l10n::Get(l10n::StringId::StarredItems);
        if (kind == L"recent") return l10n::Get(l10n::StringId::Recent);
        if (kind == L"recycle") return l10n::Get(l10n::StringId::RecycleBin);
        if (kind == L"search") return l10n::Get(l10n::StringId::Search);
        if (kind == L"tag") return rest.empty() ? l10n::Get(l10n::StringId::Tag) : rest;
    }
    std::wstring_view v = path;
    if (v.size() > 1 && v.back() == L'\\') v.remove_suffix(1);
    auto pos = v.find_last_of(L"\\/");
    if (pos != std::wstring_view::npos && pos + 1 < v.size())
        return pulse::path::KnownFolderDisplayName(path, v.substr(pos + 1));
    return std::wstring(v);
}

static std::wstring DisplayPath(const std::wstring& path) {
    if (path.empty()) return l10n::Get(l10n::StringId::ThisPc);
    // Keep the UNC prefix. Dropping it turns \\server\share into a relative
    // path; breadcrumb clicks then resolve against the process CWD.
    return pulse::path::FriendlyPathText(path);
}

void CutSelection::Set(const std::vector<std::wstring>& paths) {
    decltype(folders_) folders;
    std::wstring_view previous;
    Names* names = nullptr;
    for (const auto& full : paths) {
        const std::wstring_view path = full;
        const auto slash = path.find_last_of(L"\\/");
        const auto prefix = path.substr(0, slash == path.npos ? 0 : slash + 1);
        const auto leaf = path.substr(prefix.size());
        // Consecutive siblings share one normalization. Relative segments need their own.
        const bool sibling = !prefix.empty() && pulse::path::IsValidFileName(leaf);
        if (!sibling || prefix != previous) {
            auto& group = folders[fs::ParentPath(full)];
            if (!group) group = std::make_shared<Names>();
            names = group.get();
            previous = sibling ? prefix : std::wstring_view{};
        }
        names->emplace(leaf);
    }
    folders_ = std::move(folders);
}

std::shared_ptr<const CutSelection::Names> CutSelection::InFolder(const std::wstring& folder) const {
    const auto it = folders_.find(folder);
    return it == folders_.end() ? nullptr : it->second;
}

// ---------------------------------------------------------------------------
// StagingTray
// ---------------------------------------------------------------------------
namespace {
struct TrayPathLess {
    bool operator()(const std::wstring& left, const std::wstring& right) const {
        return CompareStringOrdinal(left.data(), static_cast<int>(left.size()),
            right.data(), static_cast<int>(right.size()), TRUE) == CSTR_LESS_THAN;
    }
};
std::wstring NormalizeTrayPath(const std::wstring& path) {
    auto normalized = fs::NormalizePath(path);
    while (normalized.size() > 1 && normalized.back() == L'\\' &&
           normalized[normalized.size() - 2] != L':') normalized.pop_back();
    return normalized;
}
}
StagingTray::StagingTray(const StagingTray& other) : batches_(other.batches_) {
    ResetMetadataTickets();
}

StagingTray& StagingTray::operator=(const StagingTray& other) {
    if (this != &other) {
        batches_ = other.batches_;
        ResetMetadataTickets();
    }
    return *this;
}

StagingTray::StagingTray(StagingTray&& other) : batches_(std::move(other.batches_)) {
    ++other.availability_revision_;
    other.metadata_queries_exhausted_ = other.batches_.empty();
    ResetMetadataTickets();
}

StagingTray& StagingTray::operator=(StagingTray&& other) {
    if (this != &other) {
        batches_ = std::move(other.batches_);
        ++other.availability_revision_;
        other.metadata_queries_exhausted_ = other.batches_.empty();
        ResetMetadataTickets();
    }
    return *this;
}

void StagingTray::ResetMetadataTickets() {
    ++availability_revision_;
    metadata_queries_exhausted_ = batches_.empty();
    for (auto& batch : batches_) {
        batch.total_size = 0;
        for (auto& item : batch.items) {
            item.metadata_ticket = std::make_shared<TrayMetadataTicket>();
            item.metadata_state = TrayMetadataState::Pending;
            item.exists = true;
            item.is_dir = false;
            item.attrs = 0;
            item.size = 0;
        }
    }
}

void StagingTray::Collect(const std::vector<std::wstring>& paths, bool move_intent) {
    if (paths.empty()) return;
    std::set<std::wstring, TrayPathLess> seen;
    for (const auto& batch : batches_)
        for (const auto& item : batch.items) seen.insert(item.path);
    TrayBatch batch;
    batch.move_intent = move_intent;
    batch.total_size = 0;
    for (const auto& p : paths) {
        TrayItem it;
        if (p.empty()) continue;
        it.path = NormalizeTrayPath(p);
        if (!seen.insert(it.path).second) continue;
        batch.items.push_back(std::move(it));
    }
    if (!batch.items.empty()) {
        batches_.push_back(std::move(batch));
        ++availability_revision_;
        metadata_queries_exhausted_ = false;
    }
}

void StagingTray::RemoveBatch(size_t idx) {
    if (idx < batches_.size()) {
        batches_.erase(batches_.begin() + idx);
        ++availability_revision_;
    }
}

void StagingTray::RemoveItem(size_t batch_idx, size_t item_idx) {
    if (batch_idx >= batches_.size()) return;
    auto& b = batches_[batch_idx];
    if (item_idx < b.items.size()) {
        b.total_size -= std::min(b.total_size, b.items[item_idx].size);
        b.items.erase(b.items.begin() + item_idx);
        ++availability_revision_;
    }
    if (b.items.empty()) batches_.erase(batches_.begin() + batch_idx);
}

void StagingTray::Clear() {
    if (!batches_.empty()) { batches_.clear(); ++availability_revision_; }
    metadata_queries_exhausted_ = true;
}

std::vector<TrayMetadataRequest> StagingTray::BeginMetadataQueries(size_t limit) {
    std::vector<TrayMetadataRequest> requests;
    if (metadata_queries_exhausted_) return requests;
    for (auto& batch : batches_) {
        for (auto& item : batch.items) {
            if (requests.size() >= limit) return requests;
            if (item.metadata_state != TrayMetadataState::Pending) continue;
            requests.push_back({item.path, item.metadata_ticket});
            item.metadata_state = TrayMetadataState::Resolving;
        }
    }
    metadata_queries_exhausted_ = true;
    return requests;
}

void StagingTray::RetryMetadataQueries(const std::vector<TrayMetadataRequest>& requests) {
    std::unordered_set<const TrayMetadataTicket*> tickets;
    for (const auto& request : requests)
        if (const auto ticket = request.ticket.lock()) tickets.insert(ticket.get());
    for (auto& batch : batches_)
        for (auto& item : batch.items)
            if (item.metadata_state == TrayMetadataState::Resolving &&
                tickets.contains(item.metadata_ticket.get())) {
                item.metadata_state = TrayMetadataState::Pending;
                metadata_queries_exhausted_ = false;
            }
}

bool StagingTray::ApplyMetadataResults(const std::vector<TrayMetadataResult>& results) {
    std::unordered_map<const TrayMetadataTicket*, const TrayMetadataResult*> facts;
    for (const auto& result : results)
        if (const auto ticket = result.request.ticket.lock()) facts.emplace(ticket.get(), &result);
    if (facts.empty()) return false;
    bool changed = false;
    for (auto& batch : batches_) {
        for (auto& item : batch.items) {
            const auto found = facts.find(item.metadata_ticket.get());
            if (found == facts.end() || item.metadata_state != TrayMetadataState::Resolving ||
                found->second->request.path != item.path) continue;
            const auto& result = *found->second;
            if (result.state != TrayMetadataState::Ready && result.state != TrayMetadataState::Missing &&
                result.state != TrayMetadataState::Unavailable) continue;
            batch.total_size -= std::min(batch.total_size, item.size);
            item.metadata_state = result.state;
            const bool exists = result.state != TrayMetadataState::Missing;
            if (item.exists != exists) ++availability_revision_;
            item.exists = exists;
            item.attrs = result.state == TrayMetadataState::Ready ? result.attrs : 0;
            item.is_dir = (item.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
            item.size = result.state == TrayMetadataState::Ready && !item.is_dir ? result.size : 0;
            batch.total_size += item.size;
            changed = true;
        }
    }
    return changed;
}

void StagingTray::RemoveDeleted(const std::vector<std::wstring>& paths) {
    for (const auto& path : paths) {
        if (path.empty()) continue;
        const std::wstring deleted = fs::NormalizePath(path);
        for (size_t b = batches_.size(); b-- > 0;) {
            for (size_t i = batches_[b].items.size(); i-- > 0;) {
                const auto& candidate = batches_[b].items[i].path;
                const bool same = _wcsicmp(candidate.c_str(), deleted.c_str()) == 0;
                const bool child = candidate.size() > deleted.size() &&
                    _wcsnicmp(candidate.c_str(), deleted.c_str(), deleted.size()) == 0 &&
                    (deleted.back() == L'\\' || candidate[deleted.size()] == L'\\');
                if (same || child) RemoveItem(b, i);
            }
        }
    }
}

void StagingTray::ToJson(std::wstring& out) const {
    out = L"[\n";
    for (size_t i = 0; i < batches_.size(); ++i) {
        const auto& b = batches_[i];
        out += L"  {\"move\":";
        out += b.move_intent ? L"true" : L"false";
        out += L",\"items\":[";
        for (size_t j = 0; j < b.items.size(); ++j) {
            out += L"\"";
            pulse::json::Escape(b.items[j].path, out);
            out += L"\"";
            if (j + 1 < b.items.size()) out += L",";
        }
        out += L"]}";
        if (i + 1 < batches_.size()) out += L",";
        out += L"\n";
    }
    out += L"]";
}

bool StagingTray::FromJson(const std::wstring& in) {
    const json::Document doc(in);
    if (!doc.Is(json::Kind::Array)) return false;
    std::vector<TrayBatch> parsed;
    std::set<std::wstring, TrayPathLess> seen;
    for (const auto& object : doc.Root().children) {
        if (object.kind != json::Kind::Object) return false;
        TrayBatch batch;
        batch.move_intent = json::Bool(object.Find(L"move"));
        const auto* items = object.Find(L"items");
        if (!items || items->kind != json::Kind::Array) return false;
        for (const auto& value : items->children) {
            if (value.kind != json::Kind::String) return false;
            const auto& path = value.text;
            TrayItem it;
            if (path.empty()) continue;
            it.path = NormalizeTrayPath(path);
            if (!seen.insert(it.path).second) continue;
            batch.items.push_back(std::move(it));
        }
        if (!batch.items.empty()) parsed.push_back(std::move(batch));
    }
    batches_ = std::move(parsed);
    ++availability_revision_;
    metadata_queries_exhausted_ = batches_.empty();
    return true;
}

// ---------------------------------------------------------------------------
// Sidebar model
// ---------------------------------------------------------------------------
static SidebarEntry MakeKnownEntry(REFKNOWNFOLDERID fid, const wchar_t* glyph, const wchar_t* fallback,
                                   D2D1_COLOR_F color, const wchar_t* override_name = nullptr) {
    SidebarEntry e;
    e.glyph = glyph;
    e.fallback = fallback;
    e.color = color;
    PWSTR path = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(fid, 0, nullptr, &path)) && path) {
        e.path = fs::NormalizePath(path);
        e.label = override_name ? override_name : TabTitle(e.path);
        CoTaskMemFree(path);
    } else {
        e.label = override_name ? override_name : fallback;
    }
    return e;
}

// ---------------------------------------------------------------------------
// OneDrive accounts
// ---------------------------------------------------------------------------
// Explorer lists one row per signed-in account. The client records them under
// HKCU\Software\Microsoft\OneDrive\Accounts ("Personal", "Business1", …) with
// the synced root in "UserFolder"; the shell namespace would be the other
// source, but it is not worth a COM round-trip for a folder path.
constexpr const wchar_t* kOneDriveAccountsKey = L"Software\\Microsoft\\OneDrive\\Accounts";

std::wstring RegStringValue(HKEY root, const std::wstring& subkey, const wchar_t* value) {
    // One buffer big enough for a path: asking RegGetValue for the size first
    // (pvData = nullptr) proved unreliable here.
    std::wstring out(1024, L'\0');
    DWORD bytes = static_cast<DWORD>(out.size() * sizeof(wchar_t));
    if (RegGetValueW(root, subkey.c_str(), value, RRF_RT_REG_SZ, nullptr, out.data(), &bytes)
            != ERROR_SUCCESS || bytes < sizeof(wchar_t))
        return {};
    out.resize(bytes / sizeof(wchar_t));
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

// Explorer names the rows "<account name> - <Personal|tenant>"; the prefix is
// the Windows account's display name.
std::wstring WindowsAccountDisplayName() {
    wchar_t name[256]{};
    ULONG length = ARRAYSIZE(name);
    if (GetUserNameExW(NameDisplay, name, &length) && name[0]) return name;
    length = ARRAYSIZE(name);
    if (GetUserNameW(name, &length) && name[0]) return name;
    return {};
}

std::vector<SidebarEntry> BuildOneDriveEntries() {
    std::vector<SidebarEntry> out;
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kOneDriveAccountsKey, 0, KEY_READ, &root)
            != ERROR_SUCCESS)
        return out;
    const std::wstring prefix = WindowsAccountDisplayName();
    std::vector<std::wstring> keys{ L"Personal" };
    for (int i = 1; i <= 16; ++i) keys.push_back(L"Business" + std::to_wstring(i));
    for (const auto& key : keys) {
        // Relative to the already-opened Accounts key.
        const std::wstring folder = RegStringValue(root, key, L"UserFolder");
        if (folder.empty()) continue;
        const std::wstring path = fs::NormalizePath(folder);
        if (path.empty()) continue;
        const bool duplicate = std::any_of(out.begin(), out.end(),
            [&](const SidebarEntry& entry) {
                return _wcsicmp(entry.path.c_str(), path.c_str()) == 0;
            });
        if (duplicate) continue;
        std::wstring suffix = key == L"Personal"
            ? l10n::Get(l10n::StringId::OneDrivePersonal)
            : RegStringValue(root, key, L"DisplayName");
        if (suffix.empty()) suffix = RegStringValue(root, key, L"UserName");
        SidebarEntry entry;
        entry.glyph = L"\xE753";
        entry.fallback = L"1D";
        entry.color = ui::HexColor(0x2B88D8);
        entry.path = path;
        entry.label = prefix.empty() ? TabTitle(path)
            : (suffix.empty() ? prefix : prefix + L" - " + suffix);
        out.push_back(std::move(entry));
    }
    RegCloseKey(root);
    return out;
}

std::vector<int> DefaultSidebarOrder() {
    // Mirrors Explorer's navigation pane: the OneDrive accounts lead, the starred
    // root follows next to quick access, and the drive list sits near the bottom
    // ("This PC") with network locations below it. Ids, not positions: the masks
    // and menus key off them.
    return { static_cast<int>(SidebarSectionId::Cloud),
             static_cast<int>(SidebarSectionId::Starred),
             static_cast<int>(SidebarSectionId::QuickAccess),
             static_cast<int>(SidebarSectionId::Workspaces),
             static_cast<int>(SidebarSectionId::SavedSearches),
             static_cast<int>(SidebarSectionId::Tags),
             static_cast<int>(SidebarSectionId::Drives),
             static_cast<int>(SidebarSectionId::Networks) };
}

int SidebarSectionIndex(const ui::WindowViewModel& vm, int section_id) {
    for (int i = 0; i < static_cast<int>(vm.sidebar.size()); ++i)
        if (vm.sidebar[static_cast<size_t>(i)].id == section_id) return i;
    return -1;
}

std::vector<int> NormalizeSidebarOrder(const std::vector<int>& order) {
    std::vector<int> out;
    out.reserve(static_cast<size_t>(kSidebarSectionCount));
    std::array<bool, static_cast<size_t>(kSidebarSectionCount)> seen{};
    for (int id : order) {
        if (id < 0 || id >= kSidebarSectionCount) continue;
        if (seen[static_cast<size_t>(id)]) continue;
        seen[static_cast<size_t>(id)] = true;
        out.push_back(id);
    }
    if (out.empty()) return DefaultSidebarOrder();
    for (int id = 0; id < kSidebarSectionCount; ++id) {
        if (!seen[static_cast<size_t>(id)]) out.push_back(id);
    }
    return out;
}

std::vector<SidebarEntry> BuildQuickAccessDefaults(const fs::RecycleBinInfo* recycle) {
    std::vector<SidebarEntry> entries;
    SidebarEntry recent;
    recent.glyph = L"\xE823";
    recent.fallback = L"Recent";
    recent.color = ui::HexColor(0x60A5FA);
    recent.label = l10n::Get(l10n::StringId::Recent);
    recent.path = MakeRecentPath();
    recent.builtin = static_cast<int>(BuiltinQuickAccess::Recent);
    entries.push_back(std::move(recent));
    SidebarEntry desktop = MakeKnownEntry(FOLDERID_Desktop, L"\xE7F4", L"Desktop",
        ui::HexColor(0x38BDF8), l10n::Get(l10n::StringId::Desktop).c_str());
    desktop.badge = l10n::Get(l10n::StringId::Desktop);
    desktop.badge_rgb = 0x0078D4;
    desktop.builtin = static_cast<int>(BuiltinQuickAccess::Desktop);
    entries.push_back(std::move(desktop));
    SidebarEntry downloads = MakeKnownEntry(FOLDERID_Downloads, L"\xE896", L"Downloads",
        ui::HexColor(0xC084FC), l10n::Get(l10n::StringId::Downloads).c_str());
    downloads.builtin = static_cast<int>(BuiltinQuickAccess::Downloads);
    entries.push_back(std::move(downloads));
    SidebarEntry recycle_bin;
    recycle_bin.glyph = L"\xE75C";
    recycle_bin.fallback = L"Bin";
    recycle_bin.color = ui::HexColor(0x94A3B8);
    recycle_bin.label = l10n::Get(l10n::StringId::RecycleBin);
    recycle_bin.path = MakeRecyclePath();
    recycle_bin.builtin = static_cast<int>(BuiltinQuickAccess::RecycleBin);
    if (recycle && recycle->valid) {
        wchar_t occupancy[96]{};
        swprintf_s(occupancy, l10n::Get(l10n::StringId::RecycleOccupancyFormat).c_str(),
                   std::to_wstring(recycle->items).c_str(),
                   pulse::format::ByteSize(recycle->bytes).c_str());
        recycle_bin.detail = occupancy;
    }
    entries.push_back(std::move(recycle_bin));
    return entries;
}

SidebarModel BuildSidebarModel(const fs::RecycleBinInfo* recycle) {
    SidebarModel m;
    SidebarEntry starred;
    starred.glyph = L"\xE735";
    starred.fallback = L"Starred";
    starred.color = ui::HexColor(0xFBBF24);
    starred.label = l10n::Get(l10n::StringId::StarredItems);
    starred.path = MakeStarredPath();
    starred.expandable = true;
    m.starred.push_back(std::move(starred));
    m.quick_access = BuildQuickAccessDefaults(recycle);

    // OneDrive leads its own section: one row per signed-in account, the way
    // Explorer lists them. The known folder only resolves for the primary
    // account, so it stays as the fallback when the registry has nothing.
    m.cloud = BuildOneDriveEntries();
    if (m.cloud.empty()) {
        SidebarEntry onedrive = MakeKnownEntry(FOLDERID_OneDrive, L"\xE753", L"OneDrive",
            ui::HexColor(0x2B88D8), L"OneDrive");
        if (!onedrive.path.empty()) m.cloud.push_back(std::move(onedrive));
    }
    std::vector<CloudRoot> cloud_seeds;
    for (const auto& entry : m.cloud)
        cloud_seeds.push_back({entry.path, entry.label, {}, CloudRootSource::Seed, 0x42, true});
    SortCloudRoots(cloud_seeds);
    RequestCloudRootRefresh(cloud_seeds);
    const auto roots = CloudRootCatalog();
    m.cloud.clear();
    for (const auto& root : roots ? *roots : cloud_seeds)
        m.cloud.push_back(BuildCloudSidebarEntry(root));

    static const uint32_t kDrivePalette[] = { 0x60A5FA, 0x34D399, 0xFBBF24, 0xC084FC };
    DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(drives & (1 << i))) continue;
        wchar_t root[4] = { wchar_t(L'A' + i), L':', L'\\', L'\0' };
        SidebarEntry e;
        e.label = std::wstring(root, 2);
        e.detail = l10n::Get(l10n::StringId::HomeLoading);
        e.glyph = L"\xE7F1"; // HardDrive (Segoe Fluent Icons)
        e.fallback = L"Drive";
        e.path = fs::NormalizePath(std::wstring(root));
        e.is_drive = true;
        e.color = ui::HexColor(kDrivePalette[m.drives.size() % 4]);
        m.drives.push_back(std::move(e));
    }
    return m;
}

// ---------------------------------------------------------------------------
// Build window view-model
// ---------------------------------------------------------------------------
static std::wstring PaneHeaderText(const Tab& tab) {
    return tab.virtual_title.empty() ? TabTitle(tab.current_path) : tab.virtual_title;
}

static std::wstring StatusText(const Tab& tab) {
    if (tab.current_path == MakeHomePath()) return l10n::Get(l10n::StringId::Home);
    if (tab.search_content_active || tab.content_results) {
        wchar_t count[128]{};
        swprintf_s(count,l10n::Get(l10n::StringId::ContentStatusMatches).c_str(),tab.search_total);
        return count;
    }
    if (tab.loading || !tab.snapshot) return L"";
    wchar_t buf[128];
    swprintf_s(buf, l10n::Get(l10n::StringId::StatusItemsFormat).c_str(),
        tab.directory_count + tab.file_count, tab.directory_count, tab.file_count);
    return buf;
}

static std::wstring SelectionText(const Tab& tab) {
    if (tab.current_path == MakeHomePath()) return {};
    const int count = tab.SelectedCount();
    if (count <= 0) return l10n::Get(l10n::StringId::NotSelected);
    if (count == 1 && tab.snapshot && tab.selected_index >= 0 &&
        tab.selected_index < static_cast<int>(tab.EntryCount())) {
        const auto& e = tab.EntryAt(tab.selected_index);
        wchar_t buf[256];
        swprintf_s(buf, l10n::Get(l10n::StringId::SelectedOneFormat).c_str(), e.name.c_str(),
                   pulse::format::ByteSize(e.size, true).c_str());
        return buf;
    }
    wchar_t buf[64];
    swprintf_s(buf, l10n::Get(l10n::StringId::SelectedCountFormat).c_str(), count);
    // Content-search selections are summed asynchronously in BuildVm.
    if (tab.content_results || !tab.snapshot) return buf;
    uint64_t bytes = 0;
    int files = 0;
    tab.SelectionSizeSummary(&bytes, &files, nullptr);
    // Like Explorer: folder sizes are unknown here, so show the files' total.
    if (files <= 0) return buf;
    return std::wstring(buf) + L"  " + pulse::format::ByteSize(bytes, true);
}

SidebarEntry BuildCloudSidebarEntry(const CloudRoot& root) {
    SidebarEntry entry;
    entry.path = root.path;
    entry.label = root.label;
    entry.glyph = IsOneDriveCloudRoot(root) ? L"\xE753" : L"\xE8B7";
    entry.fallback = L"Cloud";
    entry.color = ui::HexColor(CloudRootColor(root));
    if (!IsOneDriveCloudRoot(root)) {
        // Query the provider's registered namespace icon on the Shell worker.
        entry.icon_path = root.source == CloudRootSource::NavigationPane &&
            !root.id.empty() && root.id.front() == L'{' ? L"::" + root.id : root.path;
    }
    return entry;
}

static ui::SidebarGroup ConvertGroup(const std::wstring& header, const std::vector<SidebarEntry>& src,
                                     bool collapsed) {
    ui::SidebarGroup g;
    g.header = header;
    g.collapsed = collapsed;
    for (const auto& e : src) {
        if (e.drive_without_media) continue;
        ui::SidebarItem it;
        it.label = e.label;
        it.detail = e.detail;
        it.icon_glyph = e.glyph;
        it.fallback_text = e.fallback;
        it.icon_color = e.color;
        it.danger = e.danger;
        it.path = e.path;
        it.icon_path = e.icon_path;
        it.use_path_icon = !e.icon_path.empty();
        it.is_drive = e.is_drive;
        it.used_ratio = e.used_ratio;
        it.badge = e.badge;
        it.badge_color = ui::HexColor(e.badge_rgb);
        it.is_tag = e.is_tag;
        it.show_count = e.show_count;
        it.count = e.count;
        it.tag_dot = e.tag_dot;
        it.expandable = e.expandable;
        g.items.push_back(std::move(it));
    }
    return g;
}

ui::SidebarGroup BuildQuickAccessGroup(const std::vector<SidebarEntry>& defaults, const model::PlacesCatalog* places,
                                       uint32_t quick_access_hidden_mask, const std::wstring& gitRoot) {
    // Built-in quick-access links the user switched off in the section menu.
    std::vector<SidebarEntry> quick_access_visible;
    quick_access_visible.reserve(defaults.size());
    for (const auto& entry : defaults) {
        if (entry.builtin >= 0 &&
            ((quick_access_hidden_mask >> entry.builtin) & 1u) != 0) continue;
        quick_access_visible.push_back(entry);
    }
    auto access = ConvertGroup(
        l10n::Get(l10n::StringId::SidebarQuickAccess), quick_access_visible, false);
    if (!gitRoot.empty() && (!places || !places->IsStarred(gitRoot)) &&
        std::none_of(access.items.begin(), access.items.end(), [&](const auto& item) {
            return _wcsicmp(fs::NormalizePath(item.path).c_str(), fs::NormalizePath(gitRoot).c_str()) == 0;
        })) {
        ui::SidebarItem project;
        wchar_t project_label[512]{};
        swprintf_s(project_label, l10n::Get(l10n::StringId::ProjectFormat).c_str(),
                   TabTitle(gitRoot).c_str());
        project.label = project_label;
        project.path = gitRoot;
        project.icon_glyph = L"\xE8B7";
        project.fallback_text = L"Repo";
        project.icon_color = ui::HexColor(0x34D399);
        project.badge = L"Git";
        project.transient_project = true;
        access.items.push_back(std::move(project));
    }
    if (places) {
        for (const auto& path : places->quick_access_paths) {
            if (std::any_of(access.items.begin(), access.items.end(), [&](const auto& existing) {
                return _wcsicmp(fs::NormalizePath(existing.path).c_str(), fs::NormalizePath(path).c_str()) == 0;
            })) continue;
            ui::SidebarItem item;
            item.label = TabTitle(path);
            item.path = path;
            item.icon_glyph = L"\xE8B7";
            item.fallback_text = L"Dir";
            item.icon_color = ui::HexColor(0xFBBF24);
            item.use_path_icon = true;
            access.items.push_back(std::move(item));
        }
        if (!places->quick_access_order.empty()) {
            std::stable_sort(access.items.begin(), access.items.end(), [&](const auto& left, const auto& right) {
                return places->QuickAccessRank(left.path) < places->QuickAccessRank(right.path);
            });
        }
    }
    return access;
}

static std::wstring EntryPathOf(const std::wstring& directory, const fs::DirEntry& e) {
    if (!e.full_path.empty()) return e.full_path;
    if (fs::IsVirtualPath(directory)) return {};
    std::wstring full = directory;
    if (!full.empty() && full.back() != L'\\') full += L'\\';
    full += e.name;
    return full;
}

static std::wstring ToLowerCopy(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(std::towlower(c));
    return s;
}

static bool WildcardMatch(const std::wstring& text, const std::wstring& pat) {
    size_t si = 0, pi = 0, star = static_cast<size_t>(-1), match = 0;
    const size_t n = text.size();
    const size_t pn = pat.size();
    while (si < n) {
        if (pi < pn && pat[pi] == L'*') {
            star = pi++;
            match = si;
        } else if (pi < pn && (pat[pi] == L'?' || pat[pi] == text[si])) {
            ++si;
            ++pi;
        } else if (star != static_cast<size_t>(-1)) {
            pi = star + 1;
            si = ++match;
        } else {
            return false;
        }
    }
    while (pi < pn && pat[pi] == L'*') ++pi;
    return pi == pn;
}

static bool NameMatchesFoldedPattern(std::wstring_view name, const std::wstring& folded_pat,
                                     bool wildcard) {
    if (folded_pat.empty()) return true;
    const std::wstring folded_name = ToLowerCopy(std::wstring(name));
    if (wildcard) return WildcardMatch(folded_name, folded_pat);
    return folded_name.find(folded_pat) != std::wstring::npos;
}

bool NameMatchesPattern(std::wstring_view name, std::wstring_view needle) {
    const std::wstring folded_pat = ToLowerCopy(std::wstring(needle));
    return NameMatchesFoldedPattern(name, folded_pat,
        folded_pat.find_first_of(L"*?") != std::wstring::npos);
}

index::ContentResultStore::Filter ContentFilter(const std::wstring& text, const PlacesCatalog& places) {
    if (text.empty()) return {};
    auto filter = model::CompileCatalogItemFilter(text, &places);
    if (!filter.Valid()) return [](const fs::DirEntry&) { return false; };
    model::ItemFilterTagLookup lookup;
    if (filter.HasTagConditions()) {
        std::vector<int> relevant_tags;
        for (const auto& clause : filter.tags)
            relevant_tags.insert(relevant_tags.end(), clause.alternatives.begin(), clause.alternatives.end());
        std::sort(relevant_tags.begin(), relevant_tags.end());
        relevant_tags.erase(std::unique(relevant_tags.begin(), relevant_tags.end()), relevant_tags.end());
        using Assignments = std::unordered_map<std::wstring, std::vector<int>>;
        auto paths = std::make_shared<Assignments>();
        for (int id : relevant_tags) {
            if (id < 0 || static_cast<size_t>(id) >= places.tags.size()) continue;
            for (const auto& path : places.tags[static_cast<size_t>(id)].paths)
                (*paths)[index::Fold(fs::NormalizePath(path))].push_back(id);
        }
        // ContentResultStore invokes this predicate on its worker thread. Hold
        // only the assignments captured here, never the mutable PlacesCatalog.
        std::shared_ptr<const Assignments> snapshot = std::move(paths);
        lookup = [snapshot = std::move(snapshot)](const std::wstring& full) -> const std::vector<int>* {
            const auto it = snapshot->find(index::Fold(fs::NormalizePath(full)));
            return it == snapshot->end() ? nullptr : &it->second;
        };
    }
    return [filter = std::move(filter), lookup = std::move(lookup),
            aliases = places.display_aliases](const fs::DirEntry& entry) {
        return filter.Matches(entry, entry.full_path, lookup,
            model::FindDisplayAlias(aliases, entry.full_path));
    };
}

static void CollectSnapshotMatches(const fs::SnapshotPtr& snapshot, const std::wstring& directory,
                                   model::FileVisibility visibility, const model::CompiledItemFilter& filter,
                                   const model::DisplayAliasSnapshot& aliases,
                                   const model::ItemFilterTagLookup& lookup, std::vector<int>& out,
                                   const fs::PaneDifferences* differences,
                                   const std::function<bool()>& cancelled = {}) {
    out.clear();
    if (!filter.Valid()) return;
    const bool bypass_visibility = directory.starts_with(L"pulse:recycle");
    const bool has_conditions = !filter.name.empty() || filter.HasTagConditions() || !filter.metadata.empty();
    const bool needs_path = (aliases && has_conditions) || filter.HasTagConditions() ||
        std::any_of(filter.metadata.begin(), filter.metadata.end(), [](const auto& term) { return term.name_in_path; });
    out.reserve(snapshot->size());
    for (size_t i = 0; i < snapshot->size(); ++i) {
        if ((i & 1023) == 0 && cancelled && cancelled()) return;
        if (differences && !differences->Include(i)) continue;
        const auto& e = (*snapshot)[i];
        if (!bypass_visibility && (!visibility.Includes(e.attrs) || !visibility.Includes(e.ancestor_visibility))) continue;
        if (!has_conditions) {
            out.push_back(static_cast<int>(i));
            continue;
        }
        const auto path = needs_path ? EntryPathOf(directory, e) : std::wstring{};
        const auto alias = e.change_record_only || !e.recycle_path.empty()
            ? std::wstring_view{} : model::FindDisplayAlias(aliases, path);
        if (filter.Matches(e, path, lookup, alias)) out.push_back(static_cast<int>(i));
    }
}

void CollectFilterMatches(const Tab& tab, const PlacesCatalog* places, std::vector<int>& out) {
    out.clear();
    if (!tab.snapshot) return;
    if (tab.content_results) {
        const size_t count = tab.EntryCount();
        out.reserve(count);
        for (size_t i = 0; i < count; ++i) out.push_back(static_cast<int>(i));
        return;
    }
    const model::ItemFilterTagLookup lookup = [places](const std::wstring& full) {
        return places ? places->TagIndicesForPath(full) : nullptr;
    };
    CollectSnapshotMatches(tab.snapshot, tab.current_path, {tab.show_hidden_files, tab.show_protected_os_files},
        model::CompileCatalogItemFilter(tab.filter_text, places),
        places ? places->display_aliases : model::DisplayAliasSnapshot{}, lookup, out,
        tab.differences_only ? tab.comparison.get() : nullptr);
    if (tab.file_groups.HasCollapsedGroups())
        std::erase_if(out, [&](int index) { return !tab.EntryVisible(index); });
}

static PaneProjection::Key MakePaneProjectionKey(const Tab& tab, const PlacesCatalog* places, SYSTEMTIME& today) {
    const auto grouping = !tab.current_path.empty() && !fs::IsVirtualPath(tab.current_path)
        ? ui::ResolveFileGrouping(tab.EffectiveViewMode(), tab.group_mode, tab.sort_column, tab.sort_direction,
                                  tab.group_direction) : ui::FileGrouping{};
    if (grouping.mode == ui::GroupMode::DateModified) GetLocalTime(&today);
    const unsigned day = today.wYear * 10000u + today.wMonth * 100u + today.wDay;
    return {tab.snapshot, tab.current_path, tab.filter_text, tab.show_hidden_files, tab.show_protected_os_files,
            places, places ? places->TagRevision() : 0, places ? places->display_aliases : nullptr, grouping, day,
            tab.differences_only ? tab.comparison : nullptr};
}

PaneSelectionProjection CaptureSelectionProjection(const Tab& tab, const PlacesCatalog& places) {
    SYSTEMTIME today{};
    const auto key = MakePaneProjectionKey(tab, &places, today);
    const auto& projection = tab.view_projection;
    PaneSelectionProjection rows;
    if (projection && projection->key.SameFilter(key)) rows.filtered = projection->rows.filtered;
    if (!rows.filtered && (!tab.ShowsEveryEntry() || !key.filter.empty())) {
        const auto filter = model::CompileCatalogItemFilter(key.filter, &places);
        const auto tags = filter.HasTagConditions() ? places.TagIndexSnapshot() : nullptr;
        rows.filter = [key, filter, tags](std::vector<int>& matches, const std::atomic_bool& cancelled) {
            const model::ItemFilterTagLookup lookup = [&tags](const std::wstring& path) {
                return tags ? PlacesCatalog::TagIndicesForPath(*tags, path) : nullptr;
            };
            CollectSnapshotMatches(key.snapshot, key.path, {key.show_hidden, key.show_protected},
                filter, key.aliases, lookup, matches, key.differences.get(), [&] { return cancelled.load(); });
        };
    }
    const bool collapsed = tab.file_groups.HasCollapsedGroups() && tab.EffectiveViewMode() == ui::ViewMode::Details;
    if (collapsed) {
        if (!projection || projection->key != key) {
            // The old grouping cannot identify hidden rows in the new view.
            rows.filtered = std::make_shared<const std::vector<int>>();
            rows.filter = {};
        } else {
            rows.reverse = projection->rows.reverse;
            rows.groups = projection->rows.groups;
            rows.positions = tab.file_groups.Positions(rows.groups);
        }
    }
    rows.current = [key, collapsed, groups = rows.groups, positions = rows.positions](
                       const Tab& live, const PlacesCatalog& catalog) {
        SYSTEMTIME date{};
        if (MakePaneProjectionKey(live, &catalog, date) != key ||
            (live.file_groups.HasCollapsedGroups() && live.EffectiveViewMode() == ui::ViewMode::Details) != collapsed)
            return false;
        if (!collapsed) return true;
        if (!live.view_projection || live.view_projection->rows.groups != groups) return false;
        const auto now = live.file_groups.Positions(groups);
        return now == positions || (now && positions && std::equal(now->groups.begin(), now->groups.end(),
            positions->groups.begin(), positions->groups.end(),
            [](const auto& a, const auto& b) { return a.collapsed == b.collapsed; }));
    };
    return rows;
}

bool PaneProjectionReady(const Tab& tab) {
    return tab.pending_view_projection && tab.pending_view_projection->ready.load(std::memory_order_acquire);
}

void SyncPaneProjection(const Tab& tab, const PlacesCatalog* places,
                        const SubmitViewProjection& submit, bool publish) {
    if (!tab.snapshot || tab.content_results) {
        tab.view_projection.reset();
        tab.pending_view_projection.reset();
        return;
    }
    SYSTEMTIME today{};
    auto key = MakePaneProjectionKey(tab, places, today);
    const bool filter_needed = !tab.ShowsEveryEntry() || !key.filter.empty();
    if (!filter_needed && key.grouping.mode == ui::GroupMode::None) {
        tab.view_projection.reset();
        tab.pending_view_projection.reset();
        return;
    }
    const auto& old = tab.view_projection;
    auto& pending = tab.pending_view_projection;
    if (old && old->key == key) {
        pending.reset();
        return;
    }
    if (pending && pending->key == key && submit) {
        if (publish && PaneProjectionReady(tab)) {
            if (pending->rows.filtered || pending->rows.grouped ||
                (!filter_needed && key.snapshot->empty()))
                tab.view_projection = std::move(pending);
            else pending.reset();
        }
        return;
    }
    const bool reuse_filter = old && old->key.SameFilter(key);
    pending = std::make_shared<PaneProjection>(key);
    const std::weak_ptr<PaneProjection> target = pending;
    const auto filter = filter_needed && !reuse_filter ? model::CompileCatalogItemFilter(key.filter, places)
                                                      : model::CompiledItemFilter{};
    const auto tags = filter.HasTagConditions() && places ? places->TagIndexSnapshot() : nullptr;
    auto work = [target, key = std::move(key), today, filter_needed, filter, tags, reuse_filter,
                       filtered = reuse_filter ? old->rows.filtered : nullptr]() mutable {
        if (target.expired()) return false;
        PaneProjection::Rows rows;
        rows.filtered = std::move(filtered);
        try {
            if (filter_needed && !reuse_filter) {
                const model::ItemFilterTagLookup lookup = [&tags](const std::wstring& path) {
                    return tags ? PlacesCatalog::TagIndicesForPath(*tags, path) : nullptr;
                };
                auto matches = std::make_shared<ui::PaneViewModel::FilterMap>();
                CollectSnapshotMatches(key.snapshot, key.path, {key.show_hidden, key.show_protected},
                    filter, key.aliases, lookup, *matches, key.differences.get(), [&target] { return target.expired(); });
                rows.filtered = std::move(matches);
            }
            if (target.expired()) return false;
            if (key.grouping.mode != ui::GroupMode::None && !key.snapshot->empty() &&
                (!rows.filtered || !rows.filtered->empty())) {
                auto grouped = ui::BuildGroupedView(key.snapshot, rows.filtered.get(),
                    key.grouping.mode, key.grouping.direction, today);
                rows.grouped = std::make_shared<const ui::PaneViewModel::FilterMap>(std::move(grouped.indices));
                rows.reverse = std::make_shared<const ui::PaneViewModel::FilterMap>(std::move(grouped.source_to_view));
                rows.groups = std::make_shared<const std::vector<ui::DateGroup>>(std::move(grouped.groups));
            }
        } catch (...) {
            rows = {};
        }
        if (const auto result = target.lock()) {
            result->rows = std::move(rows);
            result->ready.store(true, std::memory_order_release);
            return true;
        }
        return false;
    };
    // Small listings and a cached filter with grouping disabled can publish immediately.
    const bool expensive = tab.snapshot->size() >= 16'384 &&
        (!reuse_filter || pending->key.grouping.mode != ui::GroupMode::None);
    if (submit && expensive && submit(work)) return;
    work();
    tab.view_projection = std::move(pending);
}

void FillPaneViewModel(ui::PaneViewModel& out, const Pane& pane, const PlacesCatalog* places,
                       const SubmitViewProjection& submit) {
    const Tab* tab = pane.ActiveTab();
    if (!tab) return;
    // Navigation identity is independent of localized or user-defined titles.
    // In particular, the empty address is the valid This PC destination.
    out.path = fs::IsVirtualPath(tab->current_path)
        ? tab->current_path : pulse::path::FriendlyPathText(tab->current_path);
    out.navigation_motion = tab->navigation_motion;
    out.navigation_owner = tab->network_identity;
    out.navigation_revision = tab->navigation_revision;
    out.header_text = PaneHeaderText(*tab);
    out.filter_text = tab->filter_text;
    out.comparison = tab->comparison;
    out.differences_only = tab->differences_only;
    out.filter_error.clear();
    if (!tab->filter_text.empty()) {
        const auto compiled = model::CompileItemFilter(tab->filter_text);
        if (!compiled.Valid()) out.filter_error = l10n::Get(l10n::StringId::ItemFilterInvalid) +
            L": " + compiled.error_token;
    }
    out.filter_expand = pane.filter_expand;
    out.header_controls_opacity = pane.header_animation.opacity;
    out.banner_title = tab->banner_title;
    out.banner_message = tab->banner_message;
    out.network_search_root = tab->network_search_root;
    out.banner_kind = tab->listing_failed ? 3 : tab->net_readonly ? 2 : 0;
    out.banner_expansion = -1.0f;
    if (const auto& banner = tab->banner_animation; banner.MatchesPath(tab->current_path)) {
        out.banner_title = banner.title;
        out.banner_message = banner.message;
        out.network_search_root = banner.network_search_root;
        out.banner_kind = banner.kind;
        out.banner_expansion = banner.expansion.value;
    }
    out.filter_map.reset();
    out.source_to_view.reset();
    out.date_groups.reset();
    out.file_group_positions.reset();
    out.tag_dots.reset();
    out.loading = tab->loading;
    out.projection_loading = false;
    out.projection_identity_rows = false;
    out.listing_failed = tab->listing_failed;
    out.listing_error = tab->ListingErrorKind();
    out.search_retaining_results = tab->search_retaining_results;
    out.can_go_back = tab->CanGoBack();
    out.can_go_forward = tab->CanGoForward();
    std::wstring virtual_kind;
    ParsePulsePath(tab->current_path, &virtual_kind, nullptr);
    out.is_home = virtual_kind == L"home";
    out.home_collapsed_mask = tab->home_collapsed_mask;
    for (size_t group = 0; group < tab->home_group_transitions.size(); ++group) {
        const auto& transition = tab->home_group_transitions[group];
        out.home_expansion[group] = transition.initialized ? transition.value : -1.0f;
    }
    out.can_go_up = (virtual_kind == L"recycle" || virtual_kind == L"archive")
        ? true
        : (fs::IsVirtualPath(tab->current_path) ? tab->CanGoBack() || virtual_kind == L"device" : !tab->current_path.empty());
    if (out.is_home) out.can_go_up = false;
    out.is_file_system = !tab->current_path.empty() && !fs::IsVirtualPath(tab->current_path);
    out.cloud_status_column = out.is_file_system && IsUnderCloudFilesRoot(tab->current_path);
    out.git_status_column = out.is_file_system && !tab->git_root.empty();
    out.git_statuses = out.git_status_column ? tab->git_statuses : nullptr;
    out.can_create = out.is_file_system && !tab->net_readonly && !tab->listing_failed;
    out.curated_order = virtual_kind == L"starred" || virtual_kind == L"recent" || virtual_kind == L"changes";
    out.is_starred = virtual_kind == L"starred";
    out.is_recent = virtual_kind == L"recent";
    out.is_recycle = virtual_kind == L"recycle";
    out.is_search = virtual_kind == L"search" || virtual_kind == L"saved-search"
        || virtual_kind == L"recycle" || virtual_kind == L"changes";
    out.is_query_search = virtual_kind == L"search";
    if (out.is_query_search) {
        std::wstring rest;
        ParsePulsePath(tab->current_path, nullptr, &rest);
        out.search_query = rest;
        out.is_content_search = SplitSearchQueryText(rest).content.present();
        if (tab->search_retaining_results) {
            std::wstring published_kind, published_query;
            if (ParsePulsePath(tab->snapshot_path, &published_kind, &published_query) &&
                published_kind == L"search") out.search_query = std::move(published_query);
        }
    }
    out.content_results = tab->content_results;
    out.search_snippets = tab->search_snippets;
    out.recent_filter = tab->recent_filter;
    out.recent_total = out.is_recent && places ? places->recent_items.size() : 0;
    if (virtual_kind == L"recycle") {
        out.date_column_label = l10n::Get(l10n::StringId::ColumnDeleted);
    } else {
        out.date_column_label = l10n::Get(out.is_recent
            ? l10n::StringId::ColumnRecentOpened : l10n::StringId::ColumnModified);
    }
    out.selected_index = tab->selected_index;
    out.selected_count = tab->SelectedCount();
    out.selection_revision = tab->selection_revision;
    out.all_selected = tab->all_selected;
    out.selected_indices = tab->all_selected ? nullptr : &tab->selected;
    out.scroll_y = tab->scroll_y;
    out.scroll_x = tab->scroll_x;
    out.flat_view = tab->FlatView();
    out.view_mode = tab->EffectiveViewMode();
    out.view_mode_direct = tab->view_mode_direct;
    out.view_mode_revision = tab->view_mode_revision;
    out.view_generation = tab->view_generation;
    out.sort_column = tab->sort_column;
    out.sort_direction = tab->sort_direction;
    out.secondary_sort = tab->secondary_sort;
    out.group_mode = tab->group_mode;
    out.group_direction = tab->group_direction;
    out.details_column_dividers = tab->details_column_dividers;
    out.details_columns = tab->details_columns;
    out.search_column_dividers = tab->FlatView() ? tab->flat_column_dividers : tab->search_column_dividers;
    FillColumnStripView(out.column_strip, *tab);
    out.focused = pane.focused;
    out.snapshot = tab->snapshot;
    out.tag_catalog = places;
    out.display_aliases = places ? places->display_aliases : model::DisplayAliasSnapshot{};
    const uint64_t places_revision = places ? places->TagRevision() : 0;
    const bool source_changed = tab->view_cache_snapshot != tab->snapshot ||
        tab->view_cache_places != places ||
        tab->view_cache_places_revision != places_revision ||
        tab->view_cache_display_aliases != out.display_aliases;
    if (source_changed || !tab->view_tag_dots) {
        auto dots_by_row = std::make_shared<ui::RowTagDots>();
        tab->view_cache_snapshot = tab->snapshot;
        tab->view_cache_places = places;
        tab->view_cache_places_revision = places_revision;
        tab->view_cache_display_aliases = out.display_aliases;
        tab->view_tag_dots = std::move(dots_by_row);
        tab->view_row_cache = std::make_shared<ui::RowPresentationCache>();
        tab->view_row_cache->snapshot = tab->snapshot;
    }
    if (!tab->view_row_cache) {
        tab->view_row_cache = std::make_shared<ui::RowPresentationCache>();
        tab->view_row_cache->snapshot = tab->snapshot;
    }
    out.row_cache = tab->view_row_cache;
    out.tag_dots = tab->view_tag_dots;
    SyncPaneProjection(*tab, places, submit, !submit);
    const auto& projection = tab->view_projection;
    const auto& pending = tab->pending_view_projection;
    if (projection && (!pending || projection->key.SameVisibility(pending->key))) {
        const auto& rows = projection->rows;
        if (out.view_mode == ui::ViewMode::Details && rows.grouped) {
            out.filter_map = rows.grouped;
            out.source_to_view = rows.reverse;
            out.date_groups = rows.groups;
            out.file_group_positions = tab->file_groups.Positions(rows.groups);
        } else {
            out.filter_map = rows.filtered;
            out.projection_identity_rows = pending && !rows.filtered;
        }
    } else if (pending) {
        // With no previous projection, rows can be shown until grouping or
        // filtering completes only if all entries pass the visibility policy.
        out.projection_identity_rows = tab->ShowsEveryEntry() ||
            (!tab->differences_only && tab->directory_count + tab->file_count == tab->snapshot->size());
        if (!out.projection_identity_rows) {
            static const auto kNoRows = std::make_shared<const ui::PaneViewModel::FilterMap>();
            out.filter_map = kNoRows;
            out.projection_loading = true;
            out.loading = true;
        }
    }
}

std::wstring LayoutTabTitle(const LayoutTab& tab) {
    if (!tab.title.empty()) return tab.title;
    const Tab* view = tab.ActiveFolder();
    if (!view) return {};
    std::wstring name = view->virtual_title.empty()
        ? TabTitle(view->current_path) : view->virtual_title;
    const size_t n = LayoutPresetCount(tab.layout);
    if (n > 1) {
        name += L" (";
        name += std::to_wstring(n);
        name += L")";
    }
    return name;
}

void FillWindowTabStrip(ui::WindowViewModel& vm, const WindowTabs& tabs, std::span<const int> order) {
    vm.tab_groups.clear();
    vm.tab_groups.reserve(tabs.tab_groups.size());
    for (const auto& group : tabs.tab_groups)
        vm.tab_groups.push_back({group.id, group.name, group.color_rgb, group.collapsed});

    vm.tabs.clear();
    vm.tabs.reserve(tabs.items.size());
    vm.active_tab = static_cast<int>(tabs.active);
    for (size_t pos = 0; pos < tabs.items.size(); ++pos) {
        const size_t index = order.empty() ? pos : static_cast<size_t>(order[pos]);
        const auto& layout = *tabs.items[index];
        auto& tab = vm.tabs.emplace_back();
        tab.identity = &layout;
        tab.title = LayoutTabTitle(layout);
        const Tab* folder = layout.ActiveFolder();
        tab.is_home = folder && folder->current_path == MakeHomePath();
        std::wstring kind;
        tab.is_settings = folder && ParsePulsePath(folder->current_path, &kind, nullptr) && kind == L"settings";
        tab.active = index == tabs.active;
        if (tab.active) vm.active_tab = static_cast<int>(pos);
        tab.pinned = layout.pinned;
        tab.marker_rgb = layout.marker_rgb;
        if (!layout.tab_group) continue;
        for (size_t gi = 0; gi < tabs.tab_groups.size(); ++gi) {
            const auto& group = tabs.tab_groups[gi];
            if (group.id != layout.tab_group) continue;
            tab.group = static_cast<int>(gi);
            tab.color_rgb = group.color_rgb;
            tab.hidden = group.collapsed;
            break;
        }
    }
}

ui::WindowViewModel BuildWindowViewModel(const Pane& pane,
                                         const SidebarModel& sidebar, bool focused,
                                         bool maximized, bool dark, const PlacesCatalog* places,
                                         uint32_t sidebar_collapsed_mask,
                                         uint32_t sidebar_hidden_mask,
                                         bool starred_expanded,
                                         const std::vector<int>* sidebar_order,
                                         uint32_t quick_access_hidden_mask,
                                         bool include_status,
                                         const SubmitViewProjection& submit) {
    ui::WindowViewModel vm;
    const Tab* tab = pane.ActiveTab();
    if (!tab) return vm;
    // Sections are keyed by logical id and emitted in the user's order, so the
    // masks stay valid after a header drag reorders them.
    const std::vector<int> order =
        NormalizeSidebarOrder(sidebar_order ? *sidebar_order : std::vector<int>());
    std::array<ui::SidebarGroup, static_cast<size_t>(kSidebarSectionCount)> sections;
    for (int id = 0; id < kSidebarSectionCount; ++id) {
        sections[static_cast<size_t>(id)].id = id;
        sections[static_cast<size_t>(id)].collapsed = ((sidebar_collapsed_mask >> id) & 1u) != 0;
        sections[static_cast<size_t>(id)].hidden = ((sidebar_hidden_mask >> id) & 1u) != 0;
    }
    auto& workspaces = sections[static_cast<size_t>(SidebarSectionId::Workspaces)];
    auto& access = sections[static_cast<size_t>(SidebarSectionId::QuickAccess)];
    auto& savedSearches = sections[static_cast<size_t>(SidebarSectionId::SavedSearches)];
    auto& cloud = sections[static_cast<size_t>(SidebarSectionId::Cloud)];
    auto& drives = sections[static_cast<size_t>(SidebarSectionId::Drives)];
    auto& tags = sections[static_cast<size_t>(SidebarSectionId::Tags)];
    auto& nets = sections[static_cast<size_t>(SidebarSectionId::Networks)];
    auto& starred_section = sections[static_cast<size_t>(SidebarSectionId::Starred)];

    vm.focused = focused;
    vm.maximized = maximized;
    vm.dark = dark;
    vm.can_go_back = tab->CanGoBack();
    vm.can_go_forward = tab->CanGoForward();

    FillPaneViewModel(vm.pane, pane, places, submit);
    vm.pane.focused = focused;

    if (include_status) {
        vm.status.status_text = StatusText(*tab);
        // Selection bytes walk the selected rows; hit-test view models skip it.
        vm.status.selection_text = SelectionText(*tab);
    }
    vm.status.query_active=tab->search_content_active;
    vm.status.query_cancellable = !tab->search_content_stopped &&
        (tab->search_input_content || tab->content_results || tab->search_content_active) &&
        (tab->search_content_active || tab->search_awaiting_content || tab->search_live_generation);
    if (vm.status.query_active) {
        vm.status.query_text=l10n::Get(l10n::StringId::Searching);
        if (tab->content_total_files) {
            const auto scanned=std::min(tab->content_scanned_files,tab->content_total_files);
            vm.status.query_progress=static_cast<float>(static_cast<double>(scanned)/static_cast<double>(tab->content_total_files));
            wchar_t progress[128]{};
            swprintf_s(progress,l10n::Get(l10n::StringId::ContentQueryProgress).c_str(),
                static_cast<unsigned long long>(scanned),static_cast<unsigned long long>(tab->content_total_files));
            const unsigned percent = scanned == tab->content_total_files ? 100u :
                std::min(99u, static_cast<unsigned>(static_cast<double>(scanned) * 100.0 /
                    static_cast<double>(tab->content_total_files)));
            vm.status.query_text=std::to_wstring(percent)+L"%  "+progress;
        }
    }

    workspaces.header = l10n::Get(l10n::StringId::SidebarWorkspaces);
    workspaces.show_when_empty = true;
    const int current_workspace = places ? places->FindWorkspaceForPath(tab->current_path) : -1;
    if (places) {
        for (int i = 0; i < static_cast<int>(places->workspaces.size()); ++i) {
            const auto& w = places->workspaces[static_cast<size_t>(i)];
            ui::SidebarItem it;
            it.label = w.name.empty() ? TabTitle(w.root) : w.name;
            it.detail = DisplayPath(w.root);
            it.path = MakeWorkspacePath(i);
            const bool unc = fs::IsUncPath(w.root);
            it.icon_glyph = unc ? L"\xE968" : L"\xE8B7";
            it.fallback_text = L"WS";
            it.icon_color = ui::HexColor(unc ? 0x38BDF8 : 0x34D399);
            if (unc) it.badge = l10n::Get(l10n::StringId::Server);
            if (i == current_workspace)
                it.badge = l10n::Get(unc ? l10n::StringId::CurrentServer
                                         : l10n::StringId::Current);
            workspaces.items.push_back(std::move(it));
        }
    }

    access = BuildQuickAccessGroup(sidebar.quick_access, places, quick_access_hidden_mask, tab->git_root);
    starred_section = ConvertGroup(l10n::Get(l10n::StringId::StarredItems),
                                   sidebar.starred, false);
    if (!starred_section.items.empty()) {
        starred_section.items[0].expandable = true;
        starred_section.items[0].expanded = starred_expanded;
    }
    if (places && starred_expanded) {
        size_t starred_insert = starred_section.items.size();
        for (const auto& entry : places->starred_items) {
            if (entry.kind != PlaceItemKind::Folder) continue;
            ui::SidebarItem child;
            child.label = TabTitle(entry.path);
            child.path = entry.path;
            child.indent = 1;
            child.starred_child = true;
            child.icon_glyph = L"\xE8B7";
            child.fallback_text = L"Dir";
            child.icon_color = ui::HexColor(0xFBBF24);
            child.badge = entry.badge;
            child.badge_color = ui::HexColor(entry.badge_rgb);
            starred_section.items.insert(
                starred_section.items.begin() + static_cast<std::ptrdiff_t>(starred_insert),
                std::move(child));
            ++starred_insert;
        }
    }
    savedSearches = ConvertGroup(l10n::Get(l10n::StringId::SidebarSavedSearches),
                                 sidebar.saved_searches, false);
    // The title is only used by the section menus: the pane itself shows the
    // account rows without a header (see IsHeaderlessSection).
    cloud = ConvertGroup(L"OneDrive", sidebar.cloud, false);
    if (places && !places->quick_access_badges.empty()) for (auto* group : {&access, &cloud}) {
        for (auto& item : group->items) {
            if (const auto* saved = places->FindQuickAccessBadge(item.path)) {
                item.badge = saved->badge;
                item.badge_color = ui::HexColor(saved->badge_rgb);
            }
        }
    }
    drives = ConvertGroup(l10n::Get(l10n::StringId::SidebarDrives),
                          sidebar.drives, false);
    // Section icons: every header section names itself with a glyph, so the wide
    // header and the narrow rail read the same. The PC glyph (monitor on a
    // stand) keeps "This PC" apart from the monitor-only Desktop row.
    workspaces.icon_glyph = L"\xE8B7";    // folder
    access.icon_glyph = L"\xE8A9";        // app grid
    savedSearches.icon_glyph = L"\xE721"; // search
    tags.icon_glyph = L"\xE8EC";          // tag
    drives.icon_glyph = L"\xE977";        // this PC
    nets.icon_glyph = L"\xE968";          // network

    tags.header = l10n::Get(l10n::StringId::SidebarTags);
    tags.add_action = ui::SidebarAddAction::CreateTag;
    if (places) {
        for (int i = 0; i < static_cast<int>(places->tags.size()); ++i) {
            const auto& t = places->tags[static_cast<size_t>(i)];
            ui::SidebarItem tag;
            tag.label = t.name;
            tag.path = MakeTagPath(t.id);
            tag.is_tag = true;
            tag.show_count = true;
            tag.count = static_cast<int>(t.paths.size());
            tag.tag_dot = ui::HexColor(t.rgb);
            tags.items.push_back(std::move(tag));
        }
    }
    nets.header = l10n::Get(l10n::StringId::SidebarNetworkLocations);
    nets.add_action = ui::SidebarAddAction::AddNetwork;
    if (places) {
        for (const auto& n : places->networks) {
            ui::SidebarItem it;
            it.label = n.name.empty() ? TabTitle(n.unc) : n.name;
            it.detail = DisplayPath(n.unc);
            it.path = n.unc;
            it.icon_glyph = L"\xE968";
            it.fallback_text = L"Net";
            it.icon_color = ui::HexColor(0x38BDF8);
            it.status_dot = n.status != fs::NetStatus::Unknown;
            if (n.status == fs::NetStatus::Online) it.status_color = ui::HexColor(0x22C55E);
            else if (n.status == fs::NetStatus::Slow) it.status_color = ui::HexColor(0xF59E0B);
            else if (n.status == fs::NetStatus::Offline) it.status_color = ui::HexColor(0x94A3B8);
            nets.items.push_back(std::move(it));
        }
    }
    AppendSystemNetworkLocations(nets, sidebar.system_networks,
        places ? std::span<const std::wstring>(places->HiddenSidebarNetworks()) : std::span<const std::wstring>{});
    // Emit the sections in the user's order. Ids and the collapse/hide bits are
    // re-applied here because ConvertGroup builds fresh groups.
    vm.sidebar.reserve(sections.size());
    for (int id : order) {
        auto& section = sections[static_cast<size_t>(id)];
        section.id = id;
        // Header-less sections drop the title ConvertGroup set: the rows are the
        // section, so a header above them would just repeat their own name.
        if (IsHeaderlessSection(static_cast<SidebarSectionId>(id))) section.header.clear();
        section.collapsed = ((sidebar_collapsed_mask >> id) & 1u) != 0;
        section.hidden = !IsSidebarSectionAvailable(static_cast<SidebarSectionId>(id)) ||
            ((sidebar_hidden_mask >> id) & 1u) != 0;
        vm.sidebar.push_back(std::move(section));
    }

    return vm;
}

} // namespace pulse::app
