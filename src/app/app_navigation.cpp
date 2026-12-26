// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "archive_navigation.h"
#include "app_network_access.h"
#include "app_network_locations.h"
#include "app_pane_tools.h"
#include "app_terminal.h"
#include "../ops/archive.h"
// app_navigation.cpp — extracted from app_main.cpp.
#include "app_internal.h"
#include "../ui/header_sort.h"
#include "device_navigation.h"
#include "../fs/shell_namespace.h"
#include "../index/live_filename_search.h"
#include "app_column_view.h"
#include "path_aliases_ui.h"
#include "../ui/lumatext_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/batch_rename_dialog.h"
#include "../ui/quick_preview_window.h"
#include "../ui/typography.h"
#include "../ui/color_picker.h"
#include "../common/localization.h"
#include "../common/text_format.h"
#include "../common/path_utils.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "shell_selection.h"
#include <utility>
#include "entry_order_hold.h"
#include "session.h"
#include "../fs/fs_net_cache.h"
#include "net_cache_presentation.h"
#include "../fs/path_error.h"
#include "../index/search_result_merge.h"
#include "context_menu.h"
#include "batch_rename.h"
#include "search_query.h"
#include "content_search_options.h"
#include "search_refresh_log.h"
#include "link_resolve.h"
#include "resource.h"
#include "../ops/clipboard.h"
#include "../ipc/ctx_menu_util.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <thread>
#include <unordered_map>
#include <unordered_set>

using namespace pulse;

namespace pulse {
void ToggleWorkspacePin(AppState& s, const std::wstring& root) {
    if (root.empty() || fs::IsVirtualPath(root)) return;
    if (!s.places.UnpinWorkspace(root)) {
        const auto& layout = LiveLayout(s);
        std::vector<std::wstring> paths;
        std::vector<ui::ViewMode> views;
        int focus = 0;
        if (layout.root) {
            layout.root->ForEachPane([&](const app::Pane& pane) {
                if (&pane == s.pane) focus = static_cast<int>(paths.size());
                paths.push_back(pane.view.current_path);
                views.push_back(pane.view.view_mode);
            });
        }
        s.places.PinWorkspace(root, L"", static_cast<int>(layout.layout),
                              std::move(paths), std::move(views), focus);
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool IsUncPath(const std::wstring& p) {
    return fs::IsUncPath(p);
}

static std::wstring ShellViewTitle(const std::wstring& path) {
    using I = l10n::StringId;
    if (path == fs::kLibrariesPath) return l10n::Get(I::ShellLibraries);
    if (path == fs::kControlPanelPath) return l10n::Get(I::ShellControlPanel);
    if (path == fs::kApplicationsPath) return l10n::Get(I::ShellApplications);
    const auto split = path.find_last_of(L"\\/");
    auto name = split == std::wstring::npos ? path : path.substr(split + 1);
    if (name.size() > 11) name.resize(name.size() - 11);
    return name;
}

static void FailListing(AppState& s, app::Tab& tab, DWORD error) {
    tab.loading = false;
    tab.pending_generation = 0;
    tab.pending_launched_file = {};
    s.explicit_entry_refreshes.erase(&tab);
    tab.SetListingFailure(error);
}

static uint64_t AdmitListingRequest(AppState& s, app::Tab& tab, uint64_t generation) {
    if (!generation) {
        tab.applied_generation = std::max(tab.applied_generation, s.worker.ResultWatermark());
        FailListing(s, tab, ERROR_BUSY);
    }
    return generation;
}

void PumpUncProbe(AppState& s) {
    if (!s.hwnd) return;
    while (const auto* pending = s.probe_scheduler.Pending()) {
        const auto request = *pending;
        if (fs::StartUncProbe(s.hwnd, WM_NET_PROBE, request.path, request.id)) {
            s.probe_scheduler.BeginPending();
            return;
        }
        const DWORD error = GetLastError();
        if (error == ERROR_BUSY) return;
        s.probe_scheduler.BeginPending();
        s.probe_scheduler.Finish(request.id);
        fs::UncProbeResult result;
        result.probe_id = request.id;
        result.unc = request.path;
        result.error_code = error ? error : ERROR_GEN_FAILURE;
        ApplyUncProbeResult(s, result);
    }
}

void ApplyUncProbeResult(AppState& s, const fs::UncProbeResult& result) {
    const bool completed = s.probe_scheduler.Finish(result.probe_id);
    const bool accepted = s.probe_scheduler.Accept(result.unc, result.probe_id, result.final);
    if (accepted && fs::ClassifyPathError(result.error_code) != fs::PathError::Cancelled) {
        s.places.SetNetworkStatus(result.unc, result.status, result.rtt_ms);
        ForEachPane(s, [&](app::Pane& pane) {
            app::Tab* tab = pane.ActiveTab();
            if (!tab || tab->current_path != result.unc) return;
            // A reachability probe cannot replace the result of enumerating this folder.
            if (tab->pending_generation || NetworkForegroundRequestPending(s, *tab) ||
                s.explicit_entry_refreshes.contains(tab) ||
                (tab->listing_failed && !tab->listing_probe_failure && tab->listing_error_path == result.unc)) return;
            if (result.status == fs::NetStatus::Online || result.status == fs::NetStatus::Slow) {
                tab->net_readonly = false;
                if (tab->listing_probe_failure || tab->banner_type == app::BannerType::Offline) {
                    tab->ClearListingFailure();
                    tab->ClearBanner();
                }
            } else {
                tab->SetListingFailure(result.error_code, true);
            }
        });
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
    if (completed) PumpUncProbe(s);
}

void RequestUncProbe(AppState& s, std::wstring unc) {
    if (!fs::IsUncPath(unc) || !s.hwnd) return;
    bool foreground_pending = false;
    ForEachPane(s, [&](app::Pane& pane) {
        const auto* tab = pane.ActiveTab();
        if (tab && tab->current_path == unc && NetworkForegroundRequestPending(s, *tab)) foreground_pending = true;
    });
    if (foreground_pending) return;
    if (s.probe_scheduler.Enqueue(fs::NormalizePath(unc))) PumpUncProbe(s);
}

void ProbePinnedNetworks(AppState& s) {
    for (const auto& n : s.places.networks) RequestUncProbe(s, n.unc);
}

void WarmupUnc(AppState& s, const std::wstring& path) {
    if (!fs::IsUncPath(path)) return;
    RequestUncProbe(s, path);
    uint64_t gen = 0;
    if (s.store.GetOrStart(path, gen)) return;
    s.worker.Refresh(path, ui::SortColumn::Name, ui::SortDirection::Asc,
                     app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), s.store.Peek(path));
}

std::wstring PinCandidate(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return L"";
    if (tab->SelectedCount() == 1 && tab->snapshot && tab->selected_index >= 0 &&
        tab->selected_index < static_cast<int>(tab->EntryCount()) &&
        tab->EntryAt(static_cast<size_t>(tab->selected_index)).is_dir) {
        return EntryFullPath(*tab, tab->selected_index);
    }
    if (fs::IsVirtualPath(tab->current_path)) return L"";
    return tab->current_path;
}

std::wstring ProjectSearchRoot(AppState& s) {
    if (s.places.active_workspace >= 0 &&
        s.places.active_workspace < static_cast<int>(s.places.workspaces.size())) {
        return s.places.workspaces[static_cast<size_t>(s.places.active_workspace)].root;
    }
    app::Tab* tab = ActiveTab(s);
    if (!tab) return L"";
    std::wstring git = app::FindGitRoot(tab->current_path);
    if (!git.empty()) return git;
    return fs::IsVirtualPath(tab->current_path) ? L"" : tab->current_path;
}

void OpenWorkspace(AppState& s, int index, bool force_new_tab) {
    if (index < 0 || index >= static_cast<int>(s.places.workspaces.size())) return;
    const app::Workspace w = s.places.workspaces[static_cast<size_t>(index)];
    s.places.active_workspace = index;
    const std::wstring root = fs::NormalizePath(w.root);
    size_t found = static_cast<size_t>(-1);
    for (size_t i = 0; !force_new_tab && i < s.window_tabs.items.size(); ++i) {
        const app::Tab* folder = s.window_tabs.items[i]->ActiveFolder();
        if (!folder || folder->current_path.empty()) continue;
        if (_wcsicmp(fs::NormalizePath(folder->current_path).c_str(), root.c_str()) == 0) {
            found = i;
            break;
        }
    }
    if (found != static_cast<size_t>(-1)) SwitchTab(s, found);
    else NewTab(s, w.root.empty() ? pulse::path::DefaultNavigationRoot() : w.root);
    ApplyLayoutPreset(s, static_cast<app::LayoutPreset>(std::clamp(w.layout, 0, 4)));
    std::vector<app::Pane*> visible;
    if (Root(s)) Root(s)->CollectPanes(visible);
    if (w.pane_paths.empty()) {
        NavigateTo(s, w.root);
    } else {
        for (size_t i = 0; i < visible.size() && i < w.pane_paths.size(); ++i) {
            const std::wstring& pth = w.pane_paths[i];
            if (pth.empty()) continue;
            auto& tab = visible[i]->view;
            if (i < w.pane_views.size()) tab.view_mode = w.pane_views[i];
            StartLoadingPath(s, tab, pth, PathLoadReason::RestoreSession);
        }
    }
    if (!visible.empty()) FocusPane(s, visible[static_cast<size_t>(std::clamp(
        w.focused_pane, 0, static_cast<int>(visible.size()) - 1))]);
    s.places.Save();
    for (const auto& n : s.places.networks) WarmupUnc(s, n.unc);
    for (const auto& pth : w.pane_paths) WarmupUnc(s, pth);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void SetQuerySearchTitle(app::Tab& tab, const std::wstring& rest, size_t count,
                         size_t loaded = static_cast<size_t>(-1)) {
    const std::wstring needle = app::SearchDisplayNeedle(rest);
    const std::wstring shown = needle.empty() ? l10n::Get(l10n::StringId::Search) : needle;
    wchar_t title[512]{};
    if (loaded != static_cast<size_t>(-1) && count > loaded) {
        swprintf_s(title, l10n::Get(l10n::StringId::SearchResultsPartialFormat).c_str(),
                   shown.c_str(), count, loaded);
    } else {
        swprintf_s(title, l10n::Get(l10n::StringId::SearchResultsFormat).c_str(),
                   shown.c_str(), count);
    }
    tab.virtual_title = title;
}

index::Query MakeSearchPageQuery(const app::Tab& tab, const std::wstring& rest,
                                        size_t offset) {
    const auto split = app::SplitSearchQueryText(rest);
    index::Query q;
    q.needle = app::ApplyContentSearchGuards(split.filename_needle, split);
    q.path_prefix = split.path_prefix;
    q.offset = offset;
    q.limit = index::kSearchUiPageSize;
    q.rank = tab.search_relevance;
    q.sort = index::ResultSort::Name;
    q.sort_desc = tab.sort_direction == ui::SortDirection::Desc;
    switch (tab.sort_column) {
    case ui::SortColumn::Size: q.sort = index::ResultSort::Size; break;
    case ui::SortColumn::Mtime: q.sort = index::ResultSort::Mtime; break;
    default: q.sort = index::ResultSort::Name; break;
    }
    if (tab.search_relevance) q.sort = index::ResultSort::Index;
    return q;
}

void DispatchIndexSearch(AppState& s, const index::Query& query, uint32_t id) {
    // Both providers return candidates from the beginning of their own ordering.
    // The UI then merges, globally sorts and applies the requested page offset.
    index::Query provider_query = query;
    if (!s.appPrefs.search_pinyin) provider_query.needle = L"nopinyin: " + provider_query.needle;
    provider_query.offset = 0;
    provider_query.limit = (std::min)(index::kSearchPageCap,
        query.offset > index::kSearchPageCap - (std::min)(query.limit, index::kSearchPageCap)
            ? index::kSearchPageCap : query.offset + query.limit);
    std::erase_if(s.pendingIndexSearches, [&](const auto& item) { return item.second.query.session_id == query.session_id; });
    AppState::PendingIndexSearch pending;
    pending.query = query;
    const bool unc_search = !index::TransientFilenameSearchRoot(query.path_prefix).empty();
    pending.local_ready = unc_search;
    pending.network_ready = !unc_search && s.networkIndex.Roots().empty();
    if (!s.appPrefs.search_pinyin) pending.query.needle = L"nopinyin: " + pending.query.needle;
    if (const auto aliases = s.places.display_aliases) {
        if (!s.display_alias_search_mailbox) {
            s.display_alias_search_mailbox = std::make_shared<app::DisplayAliasSearchMailbox>(
                s.hwnd, WM_DISPLAY_ALIAS_SEARCH);
        }
        pending.display_alias_request = app::QueueDisplayAliasSearch(s.worker, aliases,
            provider_query, id, s.display_alias_search_mailbox);
    }
    s.pendingIndexSearches.emplace(id, std::move(pending));
    if (!unc_search) s.index.SearchAsync(provider_query, id);
    s.networkIndex.SearchAsync(provider_query, id);
}

void RequestSearchPage(AppState& s, app::Tab& tab, const std::wstring& rest,
                              bool reset) {
    if (!tab.search_session_id) tab.search_session_id = ++s.nextIndexReq;
    const auto split = app::SplitSearchQueryText(rest);
    if (split.content.present()) tab.network_search_root.clear();
    if (split.content.present() && (!reset || tab.search_content_empty)) {
        tab.loading = false;
        if (tab.search_content_empty) {
            tab.SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::ContentIndexNoQuery));
            tab.banner_message.clear();
        }
        return;
    }
    if (split.content.present()) {
        // All same-query refreshes keep the published list until a replacement
        // is ready. Navigation has already reset results for a different query.
        if (!tab.content_results) {
            tab.search_retaining_results = tab.snapshot && !tab.snapshot->empty();
            tab.search_entries = std::make_shared<std::vector<fs::DirEntry>>();
            tab.search_snippets = std::make_shared<std::vector<std::wstring>>();
        }
        StartIndexedContentSearch(s, tab, rest, tab.search_allow_scan);
        return;
    }
    const size_t offset = reset ? 0 : tab.search_next_offset;
    if (!reset && (tab.search_loading_more || offset >= tab.search_total ||
                   tab.search_awaiting_content || tab.search_content_active)) return;
    if (reset) {
        CancelContentSelection(s,tab);
    tab.content_results.reset();
    tab.content_selection_restore.reset();
    tab.content_count_final=false;
        tab.search_entries = std::make_shared<std::vector<fs::DirEntry>>();
        tab.search_snippets = std::make_shared<std::vector<std::wstring>>();
        if (!tab.snapshot || tab.snapshot->empty()) tab.search_total = 0;
        tab.search_next_offset = 0;
        tab.search_awaiting_content = split.content.present();
        tab.search_content_active = false;
        if (!tab.snapshot || tab.snapshot->empty()) tab.SetSnapshot(tab.search_entries);
        tab.loading = !tab.snapshot || tab.snapshot->empty();
        tab.ClearBanner();
    } else {
        tab.search_loading_more = true;
    }
    const uint32_t id = ++s.nextIndexReq;
    tab.pending_generation = id;
    tab.filename_live_generation = id;
    tab.pending_search_offset = 0;
    if (s.appPrefs.search_pinyin && !s.index.PinyinReady() && index::QueryHasPinyin(index::ParseQuery(rest))) {
        tab.SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::SearchPinyin));
        tab.banner_message = l10n::Get(l10n::StringId::PinyinPreparing);
    }
    auto query = MakeSearchPageQuery(tab, rest, 0);
    tab.network_search_root = !index::FilenameSearchRoot(query.path_prefix).empty() && s.networkIndex.UsesLiveSearch(query.path_prefix) ? query.path_prefix : std::wstring{};
    query.limit = (std::min)(index::kSearchPageCap, offset + query.limit);
    query.session_id = tab.search_session_id; query.subscribe = true;
    DispatchIndexSearch(s, query, id);
}

void ApplySearchHits(app::Tab& tab, const std::wstring& rest,
                            index::SearchResult&& result) {
    // No request is pending for a live refresh (the index re-ran the
    // subscribed query); new pages and load-more set pending_generation.
    const bool live_refresh = tab.pending_generation == 0;
    const bool had_selection = tab.SelectedCount() > 0;
    std::vector<std::wstring> keep_paths;
    if (tab.SelectedCount() > 1) {
        for (int i : tab.SelectedIndices())
            if (i >= 0 && static_cast<size_t>(i) < tab.EntryCount())
                keep_paths.push_back(tab.EntryAt(static_cast<size_t>(i)).full_path);
    }
    if (tab.selected_index >= 0 && static_cast<size_t>(tab.selected_index) < tab.EntryCount())
        tab.search_preserve_selection = tab.EntryAt(static_cast<size_t>(tab.selected_index)).full_path;
    if (tab.search_retaining_results) {
        tab.content_results.reset();
        tab.content_selection_restore.reset();
        tab.content_count_final = false;
    }
    tab.search_retaining_results = false;
    const size_t offset = tab.pending_search_offset;
    if (!tab.search_entries || offset == 0) {
        tab.search_entries = std::make_shared<std::vector<fs::DirEntry>>();
    }
    auto& entries = *tab.search_entries;
    if (offset != entries.size()) {
        tab.search_loading_more = false;
        tab.pending_generation = 0;
        return;
    }
    entries.reserve(entries.size() + result.hits.size());
    for (auto& hit : result.hits) {
        fs::DirEntry e;
        e.full_path = std::move(hit.path);
        e.name = std::move(hit.name);
        e.is_dir = hit.is_dir;
        e.size = hit.size;
        e.mtime.dwLowDateTime = static_cast<DWORD>(hit.mtime);
        e.mtime.dwHighDateTime = static_cast<DWORD>(hit.mtime >> 32);
        e.attrs = hit.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        entries.push_back(std::move(e));
    }
    tab.search_total = result.total;
    if (!tab.network_search_root.empty() && !result.error && !result.incomplete) {
        tab.SetBannerTitle(app::BannerType::Other, l10n::Get(result.scanning ?
            l10n::StringId::NetworkSearchRunning : l10n::StringId::NetworkSearchComplete));
        tab.banner_message = l10n::Get(l10n::StringId::NetworkSearchHint);
    }
    if (result.incomplete || result.error != ERROR_SUCCESS) {
        tab.SetBannerTitle(app::BannerType::SearchIncomplete, l10n::Get(l10n::StringId::SearchIncomplete));
        if (result.error != ERROR_SUCCESS) {
            wchar_t error[64]{};
            swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(), result.error);
            tab.banner_message = error;
        } else {
            tab.banner_message.clear();
        }
    } else if (tab.banner_type == app::BannerType::SearchIncomplete) {
        tab.ClearBanner();
    }
    tab.search_next_offset = entries.size();
    if (tab.search_snippets && tab.search_snippets->size() < entries.size())
        tab.search_snippets->resize(entries.size());
    if (tab.search_total > entries.size())
        SetQuerySearchTitle(tab, rest, tab.search_total, entries.size());
    else
        SetQuerySearchTitle(tab, rest, tab.search_total);
    tab.SetSnapshot(tab.search_entries);
    tab.loading = false;
    tab.search_loading_more = false;
    tab.pending_generation = 0;
    if (offset == 0 && tab.snapshot && tab.EntryCount() != 0 && !keep_paths.empty()) {
        const std::unordered_set<std::wstring> want(keep_paths.begin(), keep_paths.end());
        std::vector<int> keep;
        int focus = -1;
        for (size_t i = 0; i < tab.EntryCount(); ++i) {
            const auto& path = tab.EntryAt(i).full_path;
            if (!want.contains(path)) continue;
            keep.push_back(static_cast<int>(i));
            if (path == tab.search_preserve_selection) focus = static_cast<int>(i);
        }
        if (!keep.empty()) {
            tab.SelectIndices(keep);
            if (focus >= 0 && tab.IsSelected(focus)) {
                tab.selected_index = focus;
                tab.selection_anchor = focus;
            }
            tab.search_preserve_selection.clear();
            return;
        }
    }
    if (live_refresh && !had_selection) {
        tab.search_preserve_selection.clear();
        return;
    }
    if (offset == 0 && tab.snapshot && tab.EntryCount() != 0) {
        int selected = 0;
        if (!tab.search_preserve_selection.empty()) {
            for (size_t i = 0; i < tab.EntryCount(); ++i)
                if (tab.EntryAt(i).full_path == tab.search_preserve_selection) { selected = static_cast<int>(i); break; }
        }
        tab.SelectOnly(selected);
        tab.search_preserve_selection.clear();
    }
}

void RequestSavedSearch(AppState& s, app::Tab& tab, size_t saved_index) {
    tab.search_content_stopped = false;
    tab.content_subscription_error = ERROR_SUCCESS;
    tab.content_subscription_failure = index::ContentSubscriptionFailure::None;
    tab.content_scan_error = ERROR_SUCCESS;
    if(!tab.search_session_id) tab.search_session_id=++s.nextIndexReq;
    const auto& saved = s.savedSearches.items();
    if (saved_index >= saved.size()) {
        tab.virtual_title = l10n::Get(l10n::StringId::SavedSearchUnavailable);
        tab.SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::CannotOpenSavedSearch));
        tab.banner_message = l10n::Get(l10n::StringId::SavedSearchRemoved);
        tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        return;
    }
    const app::SavedSearch& search = saved[saved_index];
    const auto previous = tab.search_retaining_results ? tab.content_results : nullptr;
    const auto retained_count = tab.search_retaining_results ? tab.EntryCount() : size_t{};
    CancelContentSelection(s,tab);
    tab.content_results.reset();
    tab.content_selection_restore.reset();
    tab.content_count_final=false;
    tab.virtual_title = search.name + L"…";
    tab.view_mode = ui::ViewMode::Details;
    tab.search_entries = std::make_shared<std::vector<fs::DirEntry>>();
    tab.search_total = 0;
    tab.SetSnapshot(tab.search_entries);
    tab.loading = true;
    const uint64_t generation = ++s.nextIndexReq;
    tab.pending_generation = generation;
    if (search.mode == app::SavedSearchMode::Name) {
        index::Query query = MakeSearchPageQuery(tab, search.query, 0);
        query.limit = (std::min)(index::kSearchPageCap, (std::max)(query.limit, retained_count));
        query.session_id=tab.search_session_id;query.subscribe=true;tab.filename_live_generation=generation;
        query.path_prefix = search.root;
        tab.network_search_root = !index::FilenameSearchRoot(query.path_prefix).empty() && s.networkIndex.UsesLiveSearch(query.path_prefix) ? query.path_prefix : std::wstring{};
        DispatchIndexSearch(s, query, static_cast<uint32_t>(generation));
        return;
    }
    tab.search_snippets = std::make_shared<std::vector<std::wstring>>();
    tab.search_content_active = search.mode == app::SavedSearchMode::Content;
    tab.content_scanned_files=0; tab.content_total_files=0;
    index::ContentSearchRequest request;
    request.generation = generation;
    request.session_id=tab.search_session_id;
    request.mode = search.mode == app::SavedSearchMode::Duplicates
        ? index::ContentSearchMode::Duplicates : index::ContentSearchMode::Content;
    app::ConfigureContentSearchOptions(s.contentSearch.GetConfig(), request);
    ConfigureContentSort(tab,request);
    request.paged_results = search.mode == app::SavedSearchMode::Content;
    if (previous && request.paged_results) {
        request.previous_results = previous;
        request.resume_previous = true;
    }
    if(search.mode == app::SavedSearchMode::Duplicates) request.maximum_hits = 10000;
    request.root = search.root;
    request.needle = search.query;
    request.indexed = search.mode == app::SavedSearchMode::Content && !index::CachedTransientLocalSearch(search.root);
    request.subscribe=request.indexed;tab.search_live_generation=request.subscribe ? generation : 0;
    request.recursive = search.recursive;
    s.contentSearch.SearchAsync(std::move(request));
}

void AppendContentHits(app::Tab& tab, std::vector<index::ContentHit> hits) {
    if (!tab.search_entries)
        tab.search_entries = std::make_shared<std::vector<fs::DirEntry>>();
    if (!tab.search_snippets)
        tab.search_snippets = std::make_shared<std::vector<std::wstring>>();
    auto& entries = *tab.search_entries;
    auto& snippets = *tab.search_snippets;
    entries.reserve(entries.size() + hits.size());
    snippets.reserve(snippets.size() + hits.size());
    for (auto& hit : hits) {
        fs::DirEntry entry;
        entry.full_path = std::move(hit.path);
        entry.name = std::move(hit.name);
        entry.size = hit.size;
        entry.mtime.dwLowDateTime = static_cast<DWORD>(hit.modified);
        entry.mtime.dwHighDateTime = static_cast<DWORD>(hit.modified >> 32);
        entry.attrs = FILE_ATTRIBUTE_NORMAL;
        std::wstring snippet = hit.snippet;
        if (hit.line) {
            snippet = L"L" + std::to_wstring(hit.line);
            if (!hit.snippet.empty()) snippet += L"  " + hit.snippet;
        }
        entries.push_back(std::move(entry));
        snippets.push_back(std::move(snippet));
    }
    tab.search_total = entries.size();
    tab.search_next_offset = entries.size();
    tab.SetSnapshot(tab.search_entries);
}

void ApplyContentSearchUpdate(AppState& s, index::ContentSearchUpdate update) {
    if (!update.progress.generation) return;
    app::Tab* target = nullptr;
    size_t saved_index = 0;
    std::wstring search_kind;
    ForEachPane(s, [&](app::Pane& pane) {
        if (target) return;
        app::Tab* tab = pane.ActiveTab();
        if (!tab || (tab->pending_generation != update.progress.generation &&
            tab->search_live_generation != update.progress.generation)) return;
        std::wstring kind, rest;
        if (!app::ParsePulsePath(tab->current_path, &kind, &rest)) return;
        if (kind != L"saved-search" && kind != L"search") return;
        if (kind == L"saved-search") {
            wchar_t* end = nullptr;
            const unsigned long long parsed = wcstoull(rest.c_str(), &end, 10);
            if (!end || *end != L'\0') return;
            saved_index = static_cast<size_t>(parsed);
        }
        target = tab;
        search_kind = kind;
    });
    if (!target) return;
    if (search_kind == L"saved-search" && saved_index >= s.savedSearches.items().size()) return;
    if (update.progress.subscription_error) {
        target->content_subscription_error = update.progress.subscription_error;
        target->content_subscription_failure = update.progress.subscription_failure;
        target->search_live_generation = 0;
        target->pending_generation = 0;
        target->search_content_active = false;
        target->loading = false;
        const auto scan_message = target->content_scan_error ? target->banner_title + L": " + target->banner_message : std::wstring{};
        target->SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::ContentUpdatesPaused));
        target->banner_message = l10n::Get(l10n::StringId::ContentUpdatesPausedDesc);
        if (!scan_message.empty()) target->banner_message += L"  " + scan_message;
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (!update.progress.delta) {
        target->content_scanned_files=update.progress.scanned_files;
        target->content_total_files=update.progress.total_files;
        if (update.progress.done) target->content_scan_error = update.progress.error;
    }
    if(update.results) {
        const bool fresh=target->content_results!=update.results;
        if (fresh && target->content_results && target->selected_index >= 0 &&
            static_cast<size_t>(target->selected_index) < target->EntryCount())
            target->search_preserve_selection = target->EntryAt(static_cast<size_t>(target->selected_index)).full_path;
        target->content_results=update.results;
        if(!update.progress.delta)
            target->content_count_final=update.progress.done && update.progress.error==ERROR_SUCCESS && !update.progress.truncated;
        target->search_total=update.results->Count();
        target->search_retaining_results=false;
        target->loading=!update.progress.done && target->search_total==0;
        target->file_count=target->search_total;
        if(fresh) {
            if(target->content_sort_override) {
                index::ContentSearchRequest order;
                ConfigureContentSort(*target,order);
                target->content_results->SetSort(order.sort,order.sort_desc);
            }
            target->ClearSelection(); target->content_filter.clear(); target->content_selection_restore.reset();
            target->search_entries.reset(); target->search_snippets.reset();
            target->SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        }
        if(fresh) target->content_revision=UINT64_MAX;
    } else if (!target->content_results && (!update.hits.empty() ||
               (update.progress.done && !update.progress.error && !update.progress.truncated))) {
        AppendContentHits(*target, std::move(update.hits));
        // These rows belong to the current request, so they are usable even
        // while later batches are still arriving.
        target->search_retaining_results = false;
        target->loading = false;
    }
    if (!target->content_results && !target->search_retaining_results && !target->search_preserve_selection.empty() && target->snapshot) {
        for (size_t i = 0; i < target->EntryCount(); ++i) {
            if (target->EntryAt(i).full_path == target->search_preserve_selection) {
                target->SelectOnly(static_cast<int>(i));
                target->search_preserve_selection.clear();
                break;
            }
        }
        if (update.progress.done) target->search_preserve_selection.clear();
    }
    wchar_t item_count[64]{};
    swprintf_s(item_count, l10n::Get(l10n::StringId::ItemsCountFormat).c_str(),
               static_cast<int>(target->search_total));
    std::wstring rest;
    app::ParsePulsePath(target->current_path, nullptr, &rest);
    if (!update.progress.done && target->search_total == 0) {
        const auto needle = search_kind == L"saved-search"
            ? s.savedSearches.items()[saved_index].name : app::SearchDisplayNeedle(rest);
        wchar_t title[512]{};
        swprintf_s(title, l10n::Get(l10n::StringId::ContentFoundFormat).c_str(), needle.c_str(), target->search_total);
        target->virtual_title = title;
    } else if (search_kind == L"saved-search") {
        target->virtual_title = s.savedSearches.items()[saved_index].name + L" (" + item_count + L")";
    } else {
        SetQuerySearchTitle(*target, rest, target->search_total);
    }
    if (!update.progress.done) {
        wchar_t scanned[96]{};
        swprintf_s(scanned, l10n::Get(l10n::StringId::ScannedFilesFormat).c_str(),
                   static_cast<unsigned long long>(update.progress.scanned_files));
        target->virtual_title += scanned;
    } else {
        if (target->search_retaining_results && target->snapshot_path != target->current_path) {
            target->content_results.reset();
            target->SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        }
        target->loading = false;
        target->search_retaining_results = false;
        target->search_content_active = false;
        target->pending_generation = 0;
        if(!update.progress.delta && !update.progress.error && target->banner_type == app::BannerType::SearchIncomplete) {
            target->ClearBanner();
        }
        if (target->banner_type == app::BannerType::ContentScanRunning) {
            target->ClearBanner();
        }
        if (update.progress.truncated) {
            target->SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::ResultLimitTitle));
            target->banner_message = l10n::Get(l10n::StringId::ResultLimitMessage);
        } else if (update.progress.error != ERROR_SUCCESS &&
                   update.progress.error != ERROR_CANCELLED) {
            target->SetBannerTitle(app::BannerType::SearchIncomplete, l10n::Get(l10n::StringId::SearchIncomplete));
            wchar_t error[64]{};
            swprintf_s(error, l10n::Get(l10n::StringId::ErrorCodeFormat).c_str(),
                       update.progress.error);
            target->banner_message = error;
        }
        // A live delta is a refresh, not a new result list: never invent a
        // selection (and never pre-empt a pending path restore).
        if (!update.progress.delta && target->EntryCount() && target->selected_index < 0 &&
            target->search_preserve_selection.empty() && !target->content_selection_restore)
            target->SelectOnly(0);
    }
    if(target->content_results) RefreshContentResults(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void DeliverIndexSearchResult(AppState& s, uint32_t id,
                                     index::SearchResult&& result) {
    if (id == s.paletteSearchId) {
        s.paletteHits = std::move(result.hits);
        s.paletteTotal = result.total;
        s.paletteSearching = false;
        if (s.menu && s.menu->IsOpen()) s.menu->RequestFilterRefresh();
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    bool applied = false;
    ForEachPane(s, [&](app::Pane& pane) {
        if (applied) return;
        app::Tab* tab = pane.ActiveTab();
        if (!tab || (tab->pending_generation != id && tab->filename_live_generation != id)) return;
        std::wstring kind, rest;
        app::ParsePulsePath(tab->current_path, &kind, &rest);
        if (kind == L"search") {
            ApplySearchHits(*tab, rest, std::move(result));
        } else if (kind == L"saved-search") {
            wchar_t* end = nullptr;
            const unsigned long long index = wcstoull(rest.c_str(), &end, 10);
            if (!end || *end != L'\0' || index >= s.savedSearches.items().size()) return;
            ApplySearchHits(*tab, s.savedSearches.items()[static_cast<size_t>(index)].name,
                            std::move(result));
        } else {
            return;
        }
        applied = true;
        InvalidateRect(s.hwnd, nullptr, FALSE);
    });
}

namespace {
void DeliverReadyIndexSearch(AppState& s, uint32_t id) {
    const auto found = s.pendingIndexSearches.find(id);
    if (found == s.pendingIndexSearches.end()) return;
    const auto& pending = found->second;
    const bool providers_ready = pending.local_ready && pending.network_ready;
    // Alias metadata can supply useful results while the filename index starts.
    if (!providers_ready && pending.display_alias_hits.empty()) return;
    auto merged = index::MergeSearchResults(pending.query, pending.local, pending.network,
        pending.display_alias_hits);
    if (pending.display_alias_request && !merged.total && !merged.scanning && !merged.error) return;
    if (providers_ready && !pending.query.subscribe && !merged.scanning && !pending.display_alias_request)
        s.pendingIndexSearches.erase(found);
    DeliverIndexSearchResult(s, id, std::move(merged));
}
}

void AcceptIndexProviderResult(AppState& s, uint32_t id,
                                      index::SearchResult&& result, bool network) {
    auto found = s.pendingIndexSearches.find(id);
    if (found == s.pendingIndexSearches.end()) return;
    auto& pending = found->second;
    if (network) {
        pending.network = std::move(result);
        pending.network_ready = true;
    } else {
        pending.local = std::move(result);
        pending.local_ready = true;
    }
    DeliverReadyIndexSearch(s, id);
}

void AcceptDisplayAliasSearchResult(AppState& s, app::DisplayAliasSearchResult result) {
    const auto found = s.pendingIndexSearches.find(result.generation);
    if (found == s.pendingIndexSearches.end()) return;
    found->second.display_alias_hits = std::move(result.hits);
    found->second.display_alias_request.reset();
    DeliverReadyIndexSearch(s, result.generation);
}

void MaybePrefetchSearchPage(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if(tab && tab->content_results) { RefreshContentResults(s); return; }
    if (!tab || tab->search_content_stopped || tab->loading || tab->search_loading_more ||
        tab->search_next_offset >= tab->search_total ||
        tab->search_awaiting_content || tab->search_content_active) return;
    std::wstring kind, rest;
    if (!app::ParsePulsePath(tab->current_path, &kind, &rest) || kind != L"search") return;
    const D2D1_RECT_F list = ListRect(s);
    const float view_h = std::max(0.0f, list.bottom - list.top);
    const float max_scroll = MaxScrollForActivePane(s);
    const float scroll_y = std::max(tab->scroll_y, s.scrollTargetY);
    if (scroll_y + view_h * 2.0f >= max_scroll)
        RequestSearchPage(s, *tab, rest, false);
}

void CancelActiveContentSearch(AppState& s, app::Tab& tab) {
    s.addressLiveDue = 0;
    if (tab.search_session_id) s.contentSearch.Cancel(tab.search_session_id);
    s.networkIndex.CancelSession(tab.search_session_id);
    tab.search_live_generation = 0;
    tab.filename_live_generation = 0;
    if(tab.search_content_active) tab.content_count_final=false;
    tab.search_content_active = false;
    tab.search_awaiting_content = false;
    tab.loading = false;
    tab.pending_generation = 0;
    MarkContentSearchStopped(tab);
    std::wstring kind, rest;
    if (app::ParsePulsePath(tab.current_path, &kind, &rest) && kind == L"search")
        SetQuerySearchTitle(tab, rest, tab.search_total);
    if(tab.content_results) {tab.content_revision=UINT64_MAX;RefreshContentResults(s);}
}

void LoadVirtualView(AppState& s, app::Tab& tab, const std::wstring& path, PathLoadReason reason) {
    CancelNetworkAuthenticationForTab(s, tab);
    if (path == app::MakeHomePath()) RequestNetworkDiscovery(s);
    tab.current_path = path;
    tab.loading = false;
    tab.pending_generation = 0;
    tab.virtual_title.clear();
    SyncVisibleWatches(s);

    std::wstring kind, rest;
    app::ParsePulsePath(path, &kind, &rest);
    if (kind == L"search" || kind == L"saved-search" || kind == L"starred" ||
        kind == L"recent" || kind == L"changes" || kind == L"networks") tab.secondary_sort = {};
    if (kind == L"networks") {
        RequestNetworkLocations(s);
        FillNetworkLocationsView(s, tab);
        return;
    }
    if (kind == L"home") {
        tab.virtual_title = l10n::Get(l10n::StringId::Home);
        tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        CancelScrollAnimation(s);
        s.home_catalog.Refresh(s.appPrefs.home_quick_access);
        return;
    }
    if (kind == L"changes") {
        LoadChangeView(s, tab, rest);
        return;
    }
    if (kind == L"workspace") {
        OpenWorkspace(s, _wtoi(rest.c_str()));
        return;
    }

    if (kind == L"tag") {
        const app::TagId tag_id = s.places.ResolveTagRef(rest);
        const int ti = s.places.FindTagIndex(tag_id);
        if (ti >= 0 && ti < static_cast<int>(s.places.tags.size())) {
            const auto& tag = s.places.tags[static_cast<size_t>(ti)];
            tab.current_path = app::MakeTagPath(tag.id);
            tab.virtual_title = tag.name;
            tab.loading = true;
            tab.SetSnapshot(nullptr);
            tab.pending_generation = AdmitListingRequest(s, tab, s.worker.LoadPaths(
                path, tag.paths, tab.sort_column, tab.sort_direction, false, {},
                app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), tab.secondary_sort));
            return;
        }
    } else if (kind == L"search") {
        // A folder or a different query cannot supply rows for this search.
        // Same-query refreshes may retain their published results.
        if (tab.snapshot_path != path) tab.SetSnapshot(nullptr);
        wchar_t title[512]{};
        swprintf_s(title, l10n::Get(l10n::StringId::SearchLoadingFormat).c_str(),
                   rest.c_str());
        tab.virtual_title = title;
        if (reason != PathLoadReason::SearchInput) tab.view_mode = ui::ViewMode::Details;
        if (reason == PathLoadReason::RestoreSession && app::SplitSearchQueryText(rest).content.present()) {
            tab.search_input_content = true;
            tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
            SetQuerySearchTitle(tab, rest, 0);
            MarkContentSearchStopped(tab);
            return;
        }
        RequestSearchPage(s, tab, rest, true);
        return;
    } else if (kind == L"saved-search") {
        wchar_t* end = nullptr;
        const unsigned long long index = wcstoull(rest.c_str(), &end, 10);
        if (end && *end == L'\0') {
            const auto& saved = s.savedSearches.items();
            if (reason == PathLoadReason::RestoreSession && index < saved.size() &&
                saved[static_cast<size_t>(index)].mode == app::SavedSearchMode::Content) {
                tab.virtual_title = saved[static_cast<size_t>(index)].name;
                tab.view_mode = ui::ViewMode::Details;
                tab.search_input_content = true;
                tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
                MarkContentSearchStopped(tab);
                return;
            }
            RequestSavedSearch(s, tab, static_cast<size_t>(index));
        } else {
            tab.virtual_title = l10n::Get(l10n::StringId::SavedSearchUnavailable);
            tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        }
        return;
    } else if (kind == L"starred") {
        tab.virtual_title = l10n::Get(l10n::StringId::StarredItems);
        tab.loading = true;
        tab.view_mode = ui::ViewMode::Details;
        tab.SetSnapshot(nullptr);
        tab.pending_generation = AdmitListingRequest(s, tab, s.worker.LoadPaths(
            path, s.places.StarredPaths(), tab.sort_column, tab.sort_direction, true, {},
            app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode)));
        return;
    } else if (kind == L"recent") {
        tab.virtual_title = l10n::Get(l10n::StringId::Recent);
        tab.loading = true;
        tab.view_mode = ui::ViewMode::Details;
        tab.SetSnapshot(nullptr);
        const auto filter = static_cast<app::RecentFilter>(
            std::clamp(tab.recent_filter, 0, 2));
        const auto recent = s.places.RecentItems(filter);
        std::vector<std::wstring> paths;
        std::vector<uint64_t> opened;
        paths.reserve(recent.size());
        opened.reserve(recent.size());
        for (const auto& item : recent) {
            paths.push_back(item.path);
            opened.push_back(item.opened_at);
        }
        tab.pending_generation = AdmitListingRequest(s, tab, s.worker.LoadPaths(
            path, std::move(paths), tab.sort_column, tab.sort_direction, true,
            std::move(opened), app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode)));
        return;
    } else if (kind == L"recycle") {
        tab.virtual_title = l10n::Get(l10n::StringId::RecycleBin);
        tab.loading = true;
        tab.view_mode = ui::ViewMode::Details;
        if (!s.shot.active) {
            tab.view_mode = s.appPrefs.folder_views.Find(path).value_or(ui::ViewMode::Details);
            const auto sort = s.appPrefs.folder_views.FindSort(path).value_or(app::FolderSortPrefs{});
            tab.sort_column = sort.column;
            tab.sort_direction = sort.direction;
            tab.secondary_sort = sort.secondary;
        }
        tab.SetSnapshot(nullptr);
        tab.SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::RecycleBin));
        tab.banner_message = RecycleOccupancyText(s.recycle_info);
        tab.pending_generation = AdmitListingRequest(s, tab, s.worker.Refresh(
            path, tab.sort_column, tab.sort_direction,
            app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), {}, 0, tab.secondary_sort));
        return;
    } else if (kind == L"settings") {
        tab.virtual_title = l10n::Get(l10n::StringId::Settings);
        tab.loading = false;
        tab.SetSnapshot(std::make_shared<std::vector<fs::DirEntry>>());
        CancelScrollAnimation(s);
        s.settings.SelectPage(app::SettingsController::PageFromName(rest));
        return;
    }
    auto entries = std::make_shared<std::vector<fs::DirEntry>>();
    tab.SetSnapshot(std::move(entries));
    if (tab.snapshot && tab.EntryCount() != 0) tab.SelectOnly(0);
}

static std::pair<uint64_t, fs::SnapshotPtr> SharedListingRequest(AppState& s,
    const app::Tab& tab, const std::wstring& path) {
    std::pair<uint64_t, fs::SnapshotPtr> shared;
    if (tab.FlatView()) return shared;
    ForEachPane(s, [&](app::Pane& pane) {
        const auto* other = pane.ActiveTab();
        if (shared.first || !other || other == &tab || other->FlatView() || other->current_path != path ||
            !other->pending_generation || other->sort_column != tab.sort_column ||
            other->sort_direction != tab.sort_direction || other->secondary_sort != tab.secondary_sort) return;
        shared = {other->pending_generation, other->snapshot};
    });
    if (!shared.first) shared.first = SharedColumnStripGeneration(s, path, &tab);
    return shared;
}

static void CancelUnsharedListing(AppState& s, const app::Tab& tab) {
    if (tab.FlatView()) {
        s.worker.Cancel(tab.flat_view_root, tab.pending_generation);
        return;
    }
    bool shared_request = false;
    ForEachPane(s, [&](app::Pane& pane) {
        const auto* other = pane.ActiveTab();
        if (other && other != &tab && tab.pending_generation &&
            other->current_path == tab.current_path &&
            other->pending_generation == tab.pending_generation)
            shared_request = true;
    });
    if (!shared_request && tab.pending_generation)
        shared_request = SharedColumnStripGeneration(s, tab.current_path, &tab, tab.pending_generation) != 0;
    if (!shared_request) s.worker.Cancel(tab.current_path, tab.pending_generation);
}

static void RefreshFlatListing(AppState& s, app::Tab& tab, bool force = false) {
    if (tab.pending_generation && !force) {
        tab.flat_refresh_pending = true;
        return;
    }
    if (tab.pending_generation) s.worker.Cancel(tab.current_path, tab.pending_generation);
    if (tab.snapshot) CaptureListingSelection(tab);
    tab.flat_refresh_pending = false;
    tab.loading = !tab.snapshot && !tab.listing_failed;
    tab.pending_generation = AdmitListingRequest(s, tab, s.worker.Refresh(tab.current_path,
        tab.sort_column, tab.sort_direction, app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode),
        {}, tab.network_identity, tab.secondary_sort));
}

static void RefreshLaunchedFileListing(AppState& s, app::Tab& tab) {
    if (tab.FlatView()) RefreshFlatListing(s, tab);
    else RefreshPath(s, tab.current_path);
}

static bool ApplyLaunchedFileSelection(AppState& s, app::Tab& tab, const std::wstring& path) {
    std::vector<int> rows;
    if (!app::ApplyShellSelection(tab, s.places, {path},
            SVSI_SELECT | SVSI_DESELECTOTHERS | SVSI_ENSUREVISIBLE, rows)) return false;
    if (&tab == ActiveTab(s)) {
        EnsureRowVisible(s, tab, rows.front());
        CancelScrollAnimation(s);
        s.scrollTargetY = tab.scroll_y;
    }
    return true;
}

void SelectLaunchedFile(AppState& s, const ResolvedOpenTarget& target, app::Tab* tab) {
    if (!tab) tab = ActiveTab(s);
    if (!tab || target.file_path.empty() || !app::SameShellPath(tab->current_path, target.folder)) return;
    tab->pending_launched_file = {};
    if (ApplyLaunchedFileSelection(s, *tab, target.file_path)) return;
    const bool published = tab->snapshot && app::SameShellPath(tab->snapshot_path, tab->current_path);
    if (published && !tab->pending_generation && tab->WaitingForFileGroupProjection() &&
            app::FindShellSelectionRow(*tab, target.file_path) >= 0) {
        tab->pending_launched_file = {target.file_path, false, true};
        return;
    }
    if (!tab->filter_text.empty()) return;
    // A refresh already in progress may have enumerated before the file appeared.
    tab->pending_launched_file = {target.file_path, published && tab->pending_generation != 0};
    if (published && tab->pending_generation == 0) RefreshLaunchedFileListing(s, *tab);
}

void ApplyProjectedLaunchedFileSelection(AppState& s, app::Tab& tab) {
    if (!tab.pending_launched_file.waiting_for_projection || tab.loading ||
            tab.pending_generation || tab.WaitingForFileGroupProjection()) return;
    auto request = std::exchange(tab.pending_launched_file, {});
    ApplyLaunchedFileSelection(s, tab, request.path);
}

void StartLoadingPath(AppState& s, app::Tab& tab, const std::wstring& path, PathLoadReason reason) {
    tab.pending_image_view = false;
    const auto retained_snapshot = reason == PathLoadReason::SearchInput ? tab.snapshot : nullptr;
    const auto retained_content = reason == PathLoadReason::SearchInput ? tab.content_results : nullptr;
    const auto retained_path = reason == PathLoadReason::SearchInput ? tab.snapshot_path : std::wstring{};
    CancelNetworkAuthenticationForTab(s, tab);
    if (reason != PathLoadReason::NetworkRetry) tab.pending_network_pin.clear();
    if ((reason == PathLoadReason::Navigate || reason == PathLoadReason::LinkedPane) && !s.shot.active &&
        !tab.snapshot_path.empty() && tab.snapshot_path == tab.current_path) RememberFolderColumns(s, tab);
    CancelUnsharedListing(s, tab);
    if (tab.FlatView() && reason != PathLoadReason::NetworkRetry) {
        tab.flat_view_root.clear();
        tab.flat_refresh_pending = false;
        tab.SetSnapshot(nullptr);
    }
    tab.ClearEntryRenameHints();
    tab.pending_template_rename.clear();
    tab.pending_created_name.clear();
    tab.pending_created_names.clear();
    s.explicit_entry_refreshes.erase(&tab);
    if (tab.archive_cancel) tab.archive_cancel->store(true);
    TeardownTabSearch(s, tab);
    tab.filename_live_generation=0;
    tab.search_retaining_results = false;
    std::wstring normalized = fs::NormalizePath(path);
    if (!IsArchiveView(normalized)) tab.ClearArchiveView();
    if (normalized != tab.current_path) {
        tab.navigation_motion = ui::SurfaceMotion::Fade;
        ++tab.navigation_revision;
    }
    bool downloads = false;
    for (const auto& entry : s.sidebar.quick_access) {
        if (entry.builtin == static_cast<int>(app::BuiltinQuickAccess::Downloads) &&
            !entry.path.empty() && _wcsicmp(entry.path.c_str(), normalized.c_str()) == 0) {
            downloads = true;
            break;
        }
    }
    if (downloads && !tab.downloads_auto_sort) {
        tab.sort_before_downloads = tab.sort_column;
        tab.direction_before_downloads = tab.sort_direction;
        tab.secondary_before_downloads = tab.secondary_sort;
        tab.secondary_sort = {};
        tab.sort_column = ui::SortColumn::Mtime;
        tab.sort_direction = ui::SortDirection::Desc;
        tab.downloads_auto_sort = true;
    } else if (!downloads && tab.downloads_auto_sort) {
        tab.sort_column = tab.sort_before_downloads;
        tab.sort_direction = tab.direction_before_downloads;
        tab.secondary_sort = tab.secondary_before_downloads;
        tab.downloads_auto_sort = false;
    }
    tab.current_path = normalized;
    tab.git_statuses.reset();
    tab.git_status_refresh.reset();
    ResetInvalidPaneTools(s);
    if (reason == PathLoadReason::Navigate || reason == PathLoadReason::SearchInput)
        SynchronizePaneNavigation(s, tab);
    tab.ClearListingFailure();
    if (const auto git = s.gitRoots.find(normalized); git != s.gitRoots.end())
        tab.git_root = git->second;
    else
        tab.git_root.clear();
    tab.loading = true;
    tab.ClearSelection();
    tab.pending_selected_name.clear();
    tab.pending_selected_names.clear();
    tab.pending_ensure_selection_visible = false;
    tab.pending_launched_file = {};
    tab.pending_generation = 0;
    tab.applied_generation = 0;
    const auto history_viewport = tab.pending_history_viewport;
    if (reason != PathLoadReason::SearchInput)
        tab.scroll_y = history_viewport ? history_viewport->y : 0.0f;
    if (history_viewport) tab.scroll_x = history_viewport->x;
    tab.pending_history_viewport.reset();
    if (ActiveTab(s) == &tab) {
        s.scrollTargetY = tab.scroll_y;
        s.scrollAnimating = false;
    }
    CancelContentSelection(s,tab);
    tab.content_results.reset();
    tab.content_selection_restore.reset();
    tab.content_count_final=false;
    tab.search_entries.reset();
    tab.network_search_root.clear();
    tab.search_total = 0;
    tab.search_next_offset = 0;
    tab.pending_search_offset = 0;
    tab.search_live_generation = 0;
    tab.search_loading_more = false;
    tab.content_subscription_error = ERROR_SUCCESS;
    tab.content_subscription_failure = index::ContentSubscriptionFailure::None;
    tab.content_scan_error = ERROR_SUCCESS;
    tab.search_awaiting_content = false;
    tab.search_content_active = false;
    tab.search_content_stopped = false;
    tab.search_snippets.reset();
    if (IsArchiveView(normalized)) {
        if (!s.shot.active) {
            if (reason != PathLoadReason::RestoreSession && tab.view_mode != ui::ViewMode::Details) {
                tab.view_mode = ui::ViewMode::Details;
                ++tab.view_generation;
            }
            tab.scroll_x = 0.0f;
        }
        LoadArchiveView(s, tab);
        SyncVisibleWatches(s);
        return;
    }
    if (fs::IsShellNamespacePath(normalized)) {
        tab.virtual_title = ShellViewTitle(normalized);
        if (!fs::IsLibraryPath(normalized))
            tab.details_columns = {true, {model::DetailsColumnKind::Name}, {}};
        tab.ClearBanner();
        tab.net_readonly = false;
        tab.SetSnapshot(nullptr);
        tab.applied_generation = 0;
        tab.loading = true;
        tab.pending_generation = AdmitListingRequest(s, tab, s.worker.Refresh(normalized,
            tab.sort_column, tab.sort_direction, app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode),
            {}, 0, tab.secondary_sort));
        SyncVisibleWatches(s);
        return;
    }
    if (app::IsDeviceTab(&tab)) {
        tab.virtual_title = app::DeviceTitle(normalized);
        tab.ClearBanner();
        tab.net_readonly = !app::DeviceRegistry::Instance().FolderWritable(normalized);
        tab.SetSnapshot(nullptr);
        tab.applied_generation = 0;
        tab.loading = true;
        tab.pending_generation = AdmitListingRequest(s, tab, s.worker.Refresh(normalized,
            tab.sort_column, tab.sort_direction, app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode),
            {}, 0, tab.secondary_sort));
        SyncVisibleWatches(s);
        return;
    }
    if (fs::IsVirtualPath(normalized)) {
        LoadVirtualView(s, tab, normalized, reason);
        // Start the new producer before restoring published rows, so it cannot
        // reuse a result store belonging to a different query.
        if (reason == PathLoadReason::SearchInput && tab.pending_generation &&
            (retained_snapshot || retained_content)) {
            tab.content_results = retained_content;
            tab.SetSnapshot(retained_snapshot);
            tab.snapshot_path = retained_path;
            tab.search_retaining_results = true;
            tab.loading = true;
        }
        return;
    }
    tab.virtual_title.clear();
    tab.ClearBanner();
    if (tab.FlatView()) {
        tab.SetSnapshot(nullptr);
        RefreshFlatListing(s, tab);
        MarkNetworkForegroundListing(s, tab, false);
        SyncVisibleWatches(s);
        return;
    }
    if (!s.shot.active) {
        const auto sort = s.appPrefs.folder_views.FindSort(normalized).value_or(app::DefaultFolderSort(downloads));
        tab.sort_column = sort.column;
        tab.sort_direction = sort.direction;
        tab.secondary_sort = sort.secondary;
        const auto group = s.appPrefs.folder_views.FindGroup(normalized).value_or(app::FolderGroupPrefs{});
        if (tab.group_mode != group.mode ||
            (group.mode == ui::GroupMode::Auto && sort.column != ui::SortColumn::Mtime))
            tab.file_groups.Reset();
        tab.group_mode = group.mode;
        tab.group_direction = group.direction;
        const auto columns = s.appPrefs.folder_views.FindColumns(normalized);
        tab.details_columns = s.appPrefs.folder_views.FindColumnLayout(normalized).value_or(model::DetailsColumnPrefs{});
        if (columns) tab.details_column_dividers = *columns;
        else if (reason == PathLoadReason::RestoreSession)
            s.appPrefs.folder_views.SetColumns(normalized, tab.details_column_dividers);
        else tab.details_column_dividers = {};
        const auto saved = s.appPrefs.folder_views.Find(normalized);
        tab.pending_image_view = !saved && reason != PathLoadReason::RestoreSession &&
            s.appPrefs.image_folder_view != 0 && !normalized.empty() && !fs::IsVirtualPath(normalized);
        const auto mode = saved.value_or(reason == PathLoadReason::RestoreSession
            ? tab.view_mode : ui::ViewMode::Details);
        // Migrate older sessions/workspaces so returning later keeps their mode.
        if (!saved && reason == PathLoadReason::RestoreSession)
            s.appPrefs.folder_views.Set(normalized, mode);
        if (tab.view_mode != mode) {
            tab.view_mode = mode;
            tab.file_groups.Reset();
            ++tab.view_generation;
        }
        tab.scroll_x = history_viewport ? history_viewport->x : 0.0f;
    }
    tab.net_readonly = false;
    tab.cache_unix = 0;
    if (tab.snapshot_path != normalized) {
        tab.SetSnapshot(nullptr);
        tab.applied_generation = 0;
    }
    const bool focused = s.pane && s.pane->ActiveTab() == &tab;
    if (focused) {
        s.scrollTargetY = tab.scroll_y;
        s.scrollAnimating = false;
    }

    const auto [shared_generation, shared_snapshot] = SharedListingRequest(s, tab, normalized);

    uint64_t gen = 0;
    fs::SnapshotPtr snap;
    if (shared_generation != 0) {
        snap = shared_snapshot ? shared_snapshot : s.store.Peek(normalized);
    } else {
        snap = s.store.GetOrStart(normalized, gen);
        (void)gen;
        if (!snap) snap = s.store.Peek(normalized);
    }
    if (shared_snapshot) {
        tab.SetSnapshot(shared_snapshot);
        tab.snapshot_provisional = true;
        tab.loading = false;
        if (tab.EntryCount() != 0) tab.SelectOnly(0);
    } else if (tab.snapshot) {
        tab.loading = false;
    }
    tab.pending_generation = shared_generation != 0
        ? shared_generation
        : AdmitListingRequest(s, tab, s.worker.Refresh(normalized, tab.sort_column, tab.sort_direction,
                           app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), snap, 0, tab.secondary_sort));
    if (reason == PathLoadReason::Navigate || reason == PathLoadReason::NetworkRetry)
        MarkNetworkForegroundListing(s, tab, reason == PathLoadReason::Navigate);

    SyncVisibleWatches(s);
    if (fs::IsUncPath(normalized)) RequestUncProbe(s, normalized);
}

void ResumeTransferredTab(AppState& s, app::Tab& tab) {
    const bool was_loading = tab.loading || tab.pending_generation != 0;
    tab.pending_generation = 0;
    tab.applied_generation = 0;
    tab.notify_patch_generation = 0;
    tab.search_session_id = 0;
    tab.filename_live_generation = 0;
    tab.search_live_generation = 0;
    tab.search_loading_more = false;
    tab.loading = false;

    if (tab.FlatView()) {
        RefreshFlatListing(s, tab);
        SyncVisibleWatches(s);
        return;
    }

    if (!fs::IsVirtualPath(tab.current_path) || app::IsDeviceTab(&tab) || fs::IsShellNamespacePath(tab.current_path)) {
        if (tab.snapshot) CaptureListingSelection(tab);
        tab.PrepareEntryRefresh(false);
        tab.loading = !tab.snapshot;
        const auto [shared, snapshot] = SharedListingRequest(s, tab, tab.current_path);
        tab.pending_generation = shared ? shared : AdmitListingRequest(s, tab,
            s.worker.Refresh(tab.current_path, tab.sort_column, tab.sort_direction,
                app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), tab.snapshot, 0, tab.secondary_sort));
        SyncVisibleWatches(s);
        if (fs::IsUncPath(tab.current_path)) RequestUncProbe(s, tab.current_path);
        return;
    }

    std::wstring kind, rest;
    app::ParsePulsePath(tab.current_path, &kind, &rest);
    if (kind == L"home") {
        s.home_catalog.Refresh(s.appPrefs.home_quick_access);
        RequestNetworkDiscovery(s);
        return;
    }
    if (kind == L"settings") {
        s.settings.SelectPage(app::SettingsController::PageFromName(rest));
        return;
    }
    if (tab.search_content_stopped) return;

    // Reattach only this pane's producer. Keep its published rows and viewport
    // while the destination window takes ownership of the replacement request.
    const auto snapshot = tab.snapshot;
    const auto selected = tab.selected;
    const auto selected_index = tab.selected_index;
    const auto anchor = tab.selection_anchor;
    const auto all_selected = tab.all_selected;
    const auto scroll_x = tab.scroll_x, scroll_y = tab.scroll_y;
    const auto title = tab.virtual_title;
    const auto content = tab.content_results;
    tab.search_retaining_results = (kind == L"search" || kind == L"saved-search") && (snapshot || content);
    if (kind == L"search" && !app::SplitSearchQueryText(rest).content.present()) {
        tab.search_session_id = ++s.nextIndexReq;
        const uint32_t generation = ++s.nextIndexReq;
        tab.pending_generation = tab.filename_live_generation = generation;
        tab.pending_search_offset = 0;
        auto query = MakeSearchPageQuery(tab, rest, 0);
        query.limit = (std::min)(index::kSearchPageCap,
            (std::max)(query.limit, (std::max)(tab.search_next_offset, tab.EntryCount())));
        query.session_id = tab.search_session_id;
        query.subscribe = true;
        DispatchIndexSearch(s, query, generation);
    } else if (kind == L"search") RequestSearchPage(s, tab, rest, true);
    else if (kind == L"saved-search") {
        wchar_t* end = nullptr;
        const auto index = wcstoull(rest.c_str(), &end, 10);
        if (end && end != rest.c_str() && *end == L'\0')
            RequestSavedSearch(s, tab, static_cast<size_t>(index));
    } else if (IsArchiveView(tab.current_path)) {
        if (was_loading || !snapshot) LoadArchiveView(s, tab);
        else tab.archive_cancel.reset();
    } else if (was_loading || !snapshot) {
        LoadVirtualView(s, tab, tab.current_path);
    }
    if (snapshot) tab.SetSnapshot(snapshot);
    if (content) tab.content_results = content;
    tab.selected = selected;
    tab.selected_index = selected_index;
    tab.selection_anchor = anchor;
    tab.all_selected = all_selected;
    tab.scroll_x = scroll_x;
    tab.scroll_y = scroll_y;
    tab.virtual_title = title;
    if (snapshot || content) tab.loading = false;
    if (ActiveTab(s) == &tab) {
        s.scrollTargetY = tab.scroll_y;
        s.scrollAnimating = false;
    }
    SyncVisibleWatches(s);
}

void CancelTransferredListing(AppState& s, const app::Tab& tab) {
    CancelNetworkAuthenticationForTab(s, tab);
    CancelUnsharedListing(s, tab);
}

static void ApplyImageFolderView(AppState& s, app::Tab& tab, const app::WorkResult& res) {
    if (!tab.pending_image_view || res.flat || !res.snapshot) return;
    if (res.final) tab.pending_image_view = false;
    if (s.appPrefs.folder_views.Find(tab.current_path)) return;
    const auto choice = res.image_folder ? s.appPrefs.image_folder_view : 0;
    const auto mode = choice == 3 ? ui::ViewMode::Photos : choice == 2 ? ui::ViewMode::ExtraLargeIcons :
        choice == 1 ? ui::ViewMode::LargeIcons : ui::ViewMode::Details;
    if (mode == tab.view_mode) return;
    tab.view_mode = mode;
    tab.file_groups.Reset();
    ++tab.view_generation;
}

void ApplyWorkerResult(AppState& s, app::WorkResult& res) {
    if (Panes(s).empty()) return;
    if (!res.final) {
        NoteColumnStripResult(s, res);
        ForEachPane(s, [&](app::Pane& pane) {
            auto* tab = pane.ActiveTab();
            if (!tab || tab->current_path != res.path || tab->pending_generation != res.generation ||
                res.generation < tab->applied_generation || res.sort_column != tab->sort_column ||
                res.sort_direction != tab->sort_direction || res.secondary_sort != tab->secondary_sort ||
                res.folder_sort != app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode) || !res.snapshot) return;
            std::vector<std::wstring> names;
            std::wstring focus;
            ApplyImageFolderView(s, *tab, res);
            tab->SetSnapshot(tab->PrepareEntrySnapshot(res.snapshot, names, focus));
            tab->snapshot_provisional = true;
            tab->loading = false;
            tab->applied_generation = res.generation;
            if (fs::IsUncPath(res.path)) {
                tab->cache_unix = res.cache_unix;
                tab->SetBannerTitle(app::BannerType::Other, l10n::Get(l10n::StringId::Cache));
                tab->banner_message = res.cache_unix
                    ? app::FormatCacheAge(res.cache_unix) + L"  " + l10n::Get(l10n::StringId::Refreshing)
                    : l10n::Get(l10n::StringId::Refreshing);
            }
            if (tab->EntryCount() != 0 && tab->selected_index < 0) tab->SelectOnly(0);
        });
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (!res.flat && !res.projection_only) NoteColumnStripResult(s, res);
    if (res.error) {
        ForEachPane(s, [&](app::Pane& pane) {
            app::Tab* tab = pane.ActiveTab();
            if (!tab || tab->FlatView() != res.flat || tab->current_path != res.path ||
                res.sort_column != tab->sort_column || res.sort_direction != tab->sort_direction ||
                res.secondary_sort != tab->secondary_sort) return;
            if (res.flat && tab->pending_generation != res.generation) return;
            if (tab->pending_generation != 0 &&
                tab->pending_generation != res.generation) return;
            if (res.generation < tab->applied_generation ||
                (!tab->pending_generation && res.generation == tab->applied_generation)) return;
            tab->applied_generation = res.generation;
            const auto explicit_request = s.explicit_entry_refreshes.find(tab);
            const bool foreground = TakeNetworkForegroundListing(s, *tab, res.generation, true) ||
                (explicit_request != s.explicit_entry_refreshes.end() && explicit_request->second.path == res.path &&
                    explicit_request->second.generation == res.generation);
            if (res.flat) {
                tab->ClearSelection();
                tab->SetSnapshot(nullptr);
            }
            FailListing(s, *tab, res.error_code);
            if (res.flat && tab->flat_refresh_pending) RefreshFlatListing(s, *tab);
            if (fs::IsDevicePath(res.path)) app::SetDeviceError(*tab, static_cast<fs::DeviceError>(res.device_error));
            if (foreground && !res.cancelled) RequestNetworkAuthentication(s, *tab, res.error_code);
        });
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    const bool again = !res.flat && !res.projection_only && res.snapshot && !fs::IsVirtualPath(res.path) &&
                       s.store.IsDirty(res.path);
    if (!res.flat && !res.projection_only && res.snapshot && !fs::IsVirtualPath(res.path)) {
        s.store.Update(res.path, res.generation, res.facts ? res.facts : res.snapshot, res.identity);
    }
    if (!res.flat && !res.projection_only && !fs::IsVirtualPath(res.path)) s.gitRoots[res.path] = res.git_root;
    bool any = false;
    app::Tab* retry_launch = nullptr;
    ForEachPane(s, [&](app::Pane& pane) {
        app::Tab* tab = pane.ActiveTab();
        if (!tab || tab->FlatView() != res.flat || tab->current_path != res.path ||
                res.sort_column != tab->sort_column || res.sort_direction != tab->sort_direction ||
                res.secondary_sort != tab->secondary_sort) return;
        if (res.flat && tab->pending_generation != res.generation) return;
        if (tab->pending_generation != 0 && tab->pending_generation != res.generation) return;
        if (tab->applied_generation != 0 && res.generation < tab->applied_generation) return;
        const auto explicit_request = s.explicit_entry_refreshes.find(tab);
        const bool network_opened = TakeNetworkForegroundListing(s, *tab, res.generation);
        const bool explicit_result = explicit_request != s.explicit_entry_refreshes.end() &&
            explicit_request->second.path == res.path && explicit_request->second.generation == res.generation;
        if (explicit_result && !again) s.explicit_entry_refreshes.erase(explicit_request);
        const auto retry_renames = explicit_result && again ? tab->held_renames : std::vector<app::EntryRenameHint>{};
        if (tab->pending_generation == 0) {
            CaptureListingSelection(*tab);
            tab->PrepareEntryRefresh(false);
        }
        any = true;

        const bool focusedTab = (&pane == s.pane);
            std::vector<std::wstring> pendingNames = std::move(tab->pending_selected_names);
            std::wstring pendingFocus = std::move(tab->pending_selected_name);
            const bool ensurePendingVisible = tab->pending_ensure_selection_visible;
            tab->pending_selected_names.clear();
            tab->pending_selected_name.clear();
            tab->pending_ensure_selection_visible = false;
            std::wstring renameTarget;
            if (focusedTab) {
                renameTarget = s.pendingRenameName;
                if (renameTarget.empty() && s.renameIndex >= 0 && tab->snapshot &&
                    s.renameIndex < static_cast<int>(tab->EntryCount())) {
                    renameTarget = tab->ListingKey(tab->EntryAt(s.renameIndex));
                }
            }
            std::wstring virtual_kind;
            if (res.snapshot && app::ParsePulsePath(
                    tab->current_path, &virtual_kind, nullptr) &&
                (virtual_kind == L"starred" || virtual_kind == L"recent")) {
                for (const auto& entry : *res.snapshot) {
                    if (entry.full_path.empty() || entry.attrs == 0) continue;
                    const auto item_kind = entry.is_dir
                        ? app::PlaceItemKind::Folder : app::PlaceItemKind::File;
                    if (virtual_kind == L"starred")
                        s.places.SetStarredKind(entry.full_path, item_kind);
                    else
                        s.places.SetRecentKind(entry.full_path, item_kind);
                }
            }
            ApplyImageFolderView(s, *tab, res);
            auto listing = tab->PrepareEntrySnapshot(res.snapshot, pendingNames, pendingFocus);
            const bool unchanged = listing && listing == tab->snapshot && !res.projection_only && !tab->snapshot_provisional;
            if (!unchanged) tab->SetSnapshot(std::move(listing));
            if (!retry_renames.empty()) tab->held_renames = retry_renames;
            if (!res.projection_only && tab->git_root != res.git_root) {
                tab->git_root = res.git_root;
                tab->git_statuses.reset();
                tab->git_status_refresh.reset();
            }
            tab->loading = false;
            tab->pending_generation = 0;
            tab->applied_generation = res.generation;
            if (!res.projection_only) {
                tab->snapshot_provisional = false;
                tab->ClearListingFailure();
                tab->net_readonly = app::IsDeviceTab(tab) &&
                    !app::DeviceRegistry::Instance().FolderWritable(res.path);
                tab->ClearBanner();
                tab->cache_unix = 0;
            }
            if (!res.projection_only && network_opened) RecordNetworkLocationOpened(s, *tab);
            if (virtual_kind == L"recycle" || fs::IsRecycleViewPath(res.path)) {
                if (!ApplyQueriedRecycleInfo(s, res.recycle_info)) ApplyRecycleOccupancy(s);
            }

            bool startedRename = false;
            if (focusedTab && !renameTarget.empty() && tab->snapshot) {
                for (int i = 0; i < static_cast<int>(tab->EntryCount()); ++i) {
                    if (tab->ListingKey(tab->EntryAt(i)) != renameTarget) continue;
                    tab->file_groups.Reset();
                    tab->SelectOnly(i);
                    EnsureRowVisible(s, *tab, i);
                    s.pendingRenameName.clear();
                    if (s.renameIndex >= 0) {
                        s.renameIndex = i;
                        LayoutRenameOverlay(s);
                    } else {
                        ShowRenameOverlay(s);
                    }
                    startedRename = true;
                    break;
                }
                if (!startedRename) {
                    s.pendingRenameName = renameTarget;
                    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
                }
            }
            // A poll that retained the rows also retains the live selection,
            // including a deliberate empty selection or edits made during the poll.
            if (!startedRename && (!unchanged || ensurePendingVisible || !renameTarget.empty())) {
                if (focusedTab && !s.pendingRenameName.empty()) {
                    if (!pendingNames.empty()) tab->RemapSelection(pendingNames, pendingFocus);
                    else tab->ClearSelection();
                } else if (!pendingNames.empty()) {
                    tab->RemapSelection(pendingNames, pendingFocus);
                } else if (tab->snapshot && tab->EntryCount() != 0) {
                    tab->SelectOnly(0);
                } else {
                    tab->ClearSelection();
                }
            }
            if (focusedTab && ensurePendingVisible && tab->selected_index >= 0) {
                EnsureRowVisible(s, *tab, tab->selected_index);
                s.scrollTargetY = tab->scroll_y;
                s.scrollAnimating = false;
            }
            auto& pending_launch = tab->pending_launched_file;
            if (!pending_launch.path.empty()) {
                if (startedRename || ApplyLaunchedFileSelection(s, *tab, pending_launch.path)) {
                    pending_launch = {};
                } else if (tab->WaitingForFileGroupProjection() &&
                        app::FindShellSelectionRow(*tab, pending_launch.path) >= 0) {
                    pending_launch.waiting_for_projection = true;
                } else if (!tab->filter_text.empty() ||
                        (!again && !res.projection_only && !pending_launch.retry_missing)) {
                    pending_launch = {};
                } else if (!again) {
                    pending_launch.waiting_for_projection = false;
                    pending_launch.retry_missing = false;
                    retry_launch = tab;
                }
            }
            RevealPendingCreatedItem(s, *tab);
            if (!res.projection_only && !again) tab->pending_template_rename.clear();
            if (res.flat && tab->flat_refresh_pending) RefreshFlatListing(s, *tab);
    });
    if (again) RefreshPath(s, res.path);
    else if (retry_launch) RefreshLaunchedFileListing(s, *retry_launch);
    if (!any) return;
    if (!res.projection_only && fs::IsRecycleViewPath(res.path)) {
        s.recycle_listing_generation = res.generation;
        if (!res.recycle_info.valid) RequestRecycleOccupancy(s, res.generation);
    }
    SyncQuickPreview(s);

    s.timing.enum_ms = res.enum_ms;
    s.timing.sort_ms = res.sort_ms;
    s.timing.sort_done_ms = res.enum_ms + res.sort_ms;

    if (s.shot.active) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ProcessPendingResults(AppState& s) {
    std::queue<app::WorkResult> batch;
    {
        std::lock_guard<std::mutex> lock(s.resultMutex);
        batch = std::move(s.results);
        s.results = {};
    }
    while (!batch.empty()) {
        ApplyWorkerResult(s, batch.front());
        batch.pop();
    }
}

void CaptureListingSelection(app::Tab& tab) {
    tab.pending_selected_names.clear();
    tab.pending_selected_name.clear();
    tab.pending_ensure_selection_visible = false;
    if (!tab.snapshot || tab.SelectedCount() <= 0) return;
    for (int index : tab.SelectedIndices()) {
        if (index >= 0 && index < static_cast<int>(tab.EntryCount()))
            tab.pending_selected_names.push_back(
                tab.ListingKey(tab.EntryAt(static_cast<size_t>(index))));
    }
    if (tab.selected_index >= 0 &&
        tab.selected_index < static_cast<int>(tab.EntryCount())) {
        tab.pending_selected_name = tab.ListingKey(tab.EntryAt(static_cast<size_t>(tab.selected_index)));
    }
}

bool PathHasPendingRefresh(AppState& s, const std::wstring& path) {
    bool pending = false;
    ForEachPane(s, [&](app::Pane& pane) {
        const app::Tab* tab = pane.ActiveTab();
        if (tab && !tab->FlatView() && tab->current_path == path && tab->pending_generation != 0)
            pending = true;
    });
    return pending;
}

static void InvalidateThumbnailPath(AppState& s, const std::wstring& path, bool descendants = false) {
    s.renderer.SharedThumbnailCache()->InvalidatePath(path, descendants);
    if (!s.quickPreview.visible()) return;
    const auto shown = s.quickPreview.item();
    const auto shown_path = fs::NormalizePath(shown.path);
    std::wstring root = path;
    while (root.size() > 1 && (root.back() == L'\\' || root.back() == L'/')) root.pop_back();
    const bool same = pulse::path::EqualInsensitive(root, shown_path);
    const bool child = descendants && shown_path.size() > root.size() &&
        (shown_path[root.size()] == L'\\' || shown_path[root.size()] == L'/') &&
        pulse::path::EqualInsensitive(root, std::wstring_view(shown_path).substr(0, root.size()));
    if (same || child) s.quickPreview.Update(shown);
}

void RefreshPath(AppState& s, const std::wstring& path, RefreshReason reason) {
    const std::wstring normalized = fs::NormalizePath(path);
    if (reason != RefreshReason::Background && !normalized.empty() && !fs::IsVirtualPath(normalized))
        InvalidateThumbnailPath(s, normalized, true);
    if (reason == RefreshReason::Explicit && !normalized.empty() && !fs::IsVirtualPath(normalized))
        s.renderer.InvalidateShellIcon(normalized);
    if (s.notify_patches.pending.erase(normalized)) s.store.MarkDirty(normalized);
    InvalidateColumnStripPath(s, normalized);
    std::vector<app::Tab*> tabs;
    ForEachPane(s, [&](app::Pane& pane) {
        app::Tab* tab = pane.ActiveTab();
        if (tab && tab->current_path == normalized) {
            if (tab->FlatView()) {
                if (reason == RefreshReason::Explicit) CancelNetworkAuthenticationForTab(s, *tab);
                if (reason != RefreshReason::Background) RefreshFlatListing(s, *tab, reason == RefreshReason::Explicit);
                return;
            }
            if (reason != RefreshReason::Explicit && fs::IsUncPath(normalized) &&
                (NetworkForegroundRequestPending(s, *tab) || s.explicit_entry_refreshes.contains(tab))) return;
            if (reason == RefreshReason::Explicit) CancelNetworkAuthenticationForTab(s, *tab);
            tabs.push_back(tab);
        }
    });
    if (tabs.empty()) return;
    if (IsArchiveView(normalized)) {
        for (app::Tab* tab : tabs) LoadArchiveView(s, *tab, true);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    if (fs::IsVirtualPath(normalized) && !fs::IsRecycleViewPath(normalized) && !fs::IsDevicePath(normalized) &&
        !fs::IsShellNamespacePath(normalized)) {
        for (app::Tab* tab : tabs) {
            if (tab->search_content_stopped && reason != RefreshReason::Explicit) continue;
            // The subscribed session consumes changes since its initial snapshot,
            // including changes committed while its first scan is still running.
            const bool retain = reason != RefreshReason::Explicit &&
                (tab->search_live_generation != 0 || tab->content_subscription_error != ERROR_SUCCESS);
            if (tab->search_live_generation || tab->search_content_active || tab->content_results)
                LogSearchRefresh(reason, retain, tab->search_session_id,
                    tab->search_live_generation ? tab->search_live_generation : tab->pending_generation,
                    tab->search_content_active);
            if (retain) RefreshContentResults(s);
            else LoadVirtualView(s, *tab, normalized);
        }
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    for (auto it = s.explicit_entry_refreshes.begin(); it != s.explicit_entry_refreshes.end();) {
        bool alive = false;
        ForEachPane(s, [&](app::Pane& pane) {
            const auto* tab = pane.ActiveTab();
            if (tab == it->first && tab->current_path == it->second.path) alive = true;
        });
        if (!alive) it = s.explicit_entry_refreshes.erase(it);
        else ++it;
    }
    for (app::Tab* tab : tabs) {
        const bool explicit_refresh = reason == RefreshReason::Explicit || s.explicit_entry_refreshes.contains(tab);
        if (explicit_refresh) s.explicit_entry_refreshes[tab] = {normalized, 0};
        CaptureListingSelection(*tab);
        tab->PrepareEntryRefresh(explicit_refresh);
        // A completed failure is also a presentation to retain during background
        // retries; hiding it here makes unwatched error pages blink every poll.
        tab->loading = !tab->snapshot && (explicit_refresh || tab->applied_generation == 0);
        tab->pending_generation = 0;
    }
    for (app::Tab* tab : tabs) {
        if (tab->pending_generation != 0) continue;
        for (app::Tab* other : tabs) {
            if (other == tab || other->pending_generation == 0) continue;
            if (other->sort_column == tab->sort_column &&
                other->sort_direction == tab->sort_direction && other->secondary_sort == tab->secondary_sort) {
                tab->pending_generation = other->pending_generation;
                break;
            }
        }
        if (tab->pending_generation == 0) {
            const bool validate = reason == RefreshReason::Background && !s.explicit_entry_refreshes.contains(tab) &&
                !tab->snapshot_provisional && !tab->listing_failed && tab->snapshot_path == normalized;
            tab->pending_generation = AdmitListingRequest(s, *tab, s.worker.Refresh(
                normalized, tab->sort_column, tab->sort_direction,
                app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), {}, 0, tab->secondary_sort,
                validate ? tab->snapshot : nullptr));
        }
        if (const auto found = s.explicit_entry_refreshes.find(tab); found != s.explicit_entry_refreshes.end())
            found->second.generation = tab->pending_generation;
    }
}

void RevalidateVisibleFolders(AppState& s) {
    std::vector<std::wstring> paths = VisibleFolderPaths(s);
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    ForEachPane(s, [&](app::Pane& pane) {
        if (auto* tab = pane.ActiveTab(); tab && tab->FlatView()) RefreshFlatListing(s, *tab, true);
    });
    for (const std::wstring& path : paths) {
        app::Tab* empty = nullptr;
        for (auto& pane : Panes(s)) {
            app::Tab* tab = pane->ActiveTab();
            if (!tab || tab->FlatView() || tab->current_path != path) continue;
            if (!tab->snapshot && !tab->loading) {
                empty = tab;
                break;
            }
        }
        if (empty) StartLoadingPath(s, *empty, path);
        else RefreshPath(s, path);
    }
}

void RefreshActiveTab(AppState& s, RefreshReason reason) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    RefreshPath(s, tab->current_path, reason);
}

void ToggleFlatView(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || !fs::SupportsFlatListing(tab->current_path)) return;
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    s.pendingRenameName.clear();
    CancelPendingListRowClick(s);
    CancelScrollAnimation(s);
    s.horizontalScrollMotion.Reset();
    ++tab->view_mode_revision;
    ++tab->view_generation;
    tab->view_mode_direct = false;
    tab->file_groups.Reset();
    if (tab->FlatView()) {
        StartLoadingPath(s, *tab, tab->current_path, PathLoadReason::FlatViewToggle);
    } else {
        CancelNetworkAuthenticationForTab(s, *tab);
        CancelUnsharedListing(s, *tab);
        s.explicit_entry_refreshes.erase(tab);
        tab->ClearSelection();
        tab->ClearEntryRenameHints();
        tab->SetSnapshot(nullptr);
        tab->flat_view_root = tab->current_path;
        tab->pending_generation = 0;
        tab->applied_generation = 0;
        tab->pending_selected_names.clear();
        tab->pending_selected_name.clear();
        tab->pending_ensure_selection_visible = false;
        tab->pending_launched_file = {};
        tab->pending_template_rename.clear();
        tab->pending_created_name.clear();
        tab->pending_created_names.clear();
        tab->scroll_x = 0.0f;
        tab->scroll_y = 0.0f;
        tab->ClearListingFailure();
        tab->net_readonly = false;
        tab->ClearBanner();
        RefreshFlatListing(s, *tab);
        MarkNetworkForegroundListing(s, *tab, false);
        SyncVisibleWatches(s);
    }
    SyncColumnStrips(s);
    s.scrollTargetY = 0.0f;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void QueueSnapshotValidation(AppState& s, app::Tab& tab) {
    if (tab.FlatView() || tab.loading || tab.current_path.empty() ||
        fs::IsVirtualPath(tab.current_path) || fs::IsUncPath(tab.current_path) ||
        tab.pending_generation != 0) {
        return;
    }
    if (s.store.IsDirty(tab.current_path)) RefreshPath(s, tab.current_path);
}

bool ApplyNotifyToVisible(AppState& s, const std::wstring& path,
                                 const fs::DirNotifyEvent& event) {
    if (QueueNotifiesToVisible(s, path, std::vector<fs::DirNotifyEvent>{ event })) return true;
    s.notify_patches.pending.erase(path);
    s.store.MarkDirty(path);
    InvalidateColumnStripPath(s, path);
    return false;
}

void DropSizePatches(AppState& s, const std::wstring& path) {
    s.size_patches.erase(
        std::remove_if(s.size_patches.begin(), s.size_patches.end(),
                       [&](const AppState::CoalescedSizePatch& patch) {
                           return patch.path == path;
                       }),
        s.size_patches.end());
}

void QueueSizePatch(AppState& s, const std::wstring& path, const std::wstring& name,
                           ULONGLONG due) {
    for (auto& patch : s.size_patches) {
        if (patch.path == path && patch.name == name) {
            patch.due = due;
            patch.name = name;
            return;
        }
    }
    s.size_patches.push_back({path, name, due});
}

// Batch form of QueueSizePatch: a bulk write queues thousands of MODIFIED
// names, and the one-by-one scan above is quadratic in that case.
static void QueueSizePatches(AppState& s, const std::wstring& path,
                             const std::vector<std::wstring>& names, ULONGLONG due) {
    constexpr size_t kLinearLimit = 8;
    if (names.size() <= kLinearLimit) {
        for (const auto& name : names) QueueSizePatch(s, path, name, due);
        return;
    }
    std::unordered_map<std::wstring, size_t> index;
    index.reserve(s.size_patches.size() + names.size());
    for (size_t i = 0; i < s.size_patches.size(); ++i) {
        if (s.size_patches[i].path == path) index.emplace(s.size_patches[i].name, i);
    }
    for (const auto& name : names) {
        const std::wstring& key = name;
        const auto found = index.find(key);
        if (found != index.end()) {
            auto& patch = s.size_patches[found->second];
            patch.due = due;
            patch.name = name;
        } else {
            index.emplace(key, s.size_patches.size());
            s.size_patches.push_back({path, name, due});
        }
    }
}

template <typename T>
static T& GroupFor(std::vector<std::pair<std::wstring, T>>& groups, const std::wstring& key) {
    for (auto& group : groups) {
        if (group.first == key) return group.second;
    }
    groups.emplace_back(key, T{});
    return groups.back().second;
}

void DrainDirNotifies(AppState& s) {
    DrainNotifyPatches(s);
    std::vector<AppState::DirNotifyBatch> batch;
    {
        std::lock_guard<std::mutex> lock(s.notify_mu);
        batch.swap(s.notify_queue);
    }
    bool changed = false;
    const ULONGLONG now = GetTickCount64();
    if (!batch.empty()) {
        s.tagAdsDiscoveryChecked.Clear();
        s.tagAdsLastSnapshot = nullptr;
    }
    // The watcher queues one batch per notification buffer; during a slow bulk
    // copy that is one or two events each, so thousands can pile up behind a
    // single tick. Group the whole drain per folder and patch each folder once.
    std::vector<std::pair<std::wstring, std::vector<fs::DirNotifyEvent>>> structural_by_path;
    std::vector<std::pair<std::wstring, std::vector<std::wstring>>> modified_by_path;
    std::unordered_set<app::Tab*> flat_tabs;
    std::unordered_set<std::wstring> invalidated_paths;
    std::unordered_set<std::wstring> invalidated_trees;
    const auto invalidate = [&](const std::wstring& path, bool descendants = false) {
        auto& seen = descendants ? invalidated_trees : invalidated_paths;
        if (!seen.insert(path).second) return;
        s.renderer.InvalidateShellIcon(path);
        InvalidateThumbnailPath(s, path, descendants);
    };
    for (auto& item : batch) {
        const std::wstring path = fs::NormalizePath(item.path);
        if (!path.empty() && !fs::IsVirtualPath(path)) {
            if (item.overflow) {
                invalidate(path, true);
            }
            else for (const auto& event : item.events) {
                if (!event.name.empty()) {
                    const auto changed_path = path + (path.ends_with(L'\\') ? L"" : L"\\") + event.name;
                    invalidate(changed_path);
                }
                if (!event.old_name.empty()) {
                    const auto old_path = path + (path.ends_with(L'\\') ? L"" : L"\\") + event.old_name;
                    invalidate(old_path);
                }
            }
        }
        if (item.flat) {
            for (auto& pane : Panes(s)) {
                auto* tab = pane->ActiveTab();
                if (!tab || !tab->FlatView() || tab->current_path != path) continue;
                for (const auto& event : item.events) {
                    if (event.action != FILE_ACTION_RENAMED_NEW_NAME || event.old_name.empty()) continue;
                    const auto prefix = path.ends_with(L'\\') ? path : path + L'\\';
                    tab->HoldEntryRename(prefix + event.old_name, prefix + event.name);
                }
                flat_tabs.insert(tab);
            }
            continue;
        }
        InvalidateColumnStripPath(s, path);
        if (item.overflow) {
            DropSizePatches(s, path);
            s.store.MarkDirty(path);
            RefreshPath(s, path);
            // The refresh re-enumerates; this drain's earlier events are moot.
            GroupFor(structural_by_path, path).clear();
            GroupFor(modified_by_path, path).clear();
            changed = true;
            continue;
        }
        if (PathHasPendingRefresh(s, path)) {
            ForEachPane(s, [&](app::Pane& pane) {
                auto* tab = pane.ActiveTab();
                if (!tab || tab->FlatView() || tab->current_path != path) return;
                for (const auto& event : item.events) {
                    if (event.action == FILE_ACTION_RENAMED_NEW_NAME && !event.old_name.empty())
                        tab->HoldEntryRename(event.old_name, event.name);
                }
            });
            s.store.MarkDirty(path);
            continue;
        }
        auto& structural = GroupFor(structural_by_path, path);
        auto& modified = GroupFor(modified_by_path, path);
        for (const auto& event : item.events) {
            if (event.action == FILE_ACTION_MODIFIED) modified.push_back(event.name);
            else structural.push_back(event);
        }
    }
    for (auto* tab : flat_tabs) {
        RefreshFlatListing(s, *tab);
        changed = true;
    }
    for (const auto& [folder, names] : modified_by_path)
        QueueSizePatches(s, folder, names, now + 100);
    for (const auto& [folder, events] : structural_by_path) {
        if (events.empty()) continue;
        ForEachPane(s, [&](app::Pane& pane) {
            auto* tab = pane.ActiveTab();
            if (!tab || tab->FlatView() || tab->current_path != folder) return;
            for (const auto& event : events) {
                if (event.action == FILE_ACTION_RENAMED_NEW_NAME && !event.old_name.empty())
                    tab->HoldEntryRename(event.old_name, event.name);
            }
        });
        if (!QueueNotifiesToVisible(s, folder, events)) {
            DropSizePatches(s, folder);
            s.store.MarkDirty(folder);
            RefreshPath(s, folder);
        }
        changed = true;
    }

    std::vector<AppState::CoalescedSizePatch> due;
    std::vector<AppState::CoalescedSizePatch> keep;
    due.reserve(s.size_patches.size());
    keep.reserve(s.size_patches.size());
    for (auto& patch : s.size_patches) {
        if (patch.due <= now) due.push_back(std::move(patch));
        else keep.push_back(std::move(patch));
    }
    s.size_patches = std::move(keep);
    s.ui_schedule.directory_patch_due = 0;
    for (const auto& patch : s.size_patches)
        if (!s.ui_schedule.directory_patch_due || patch.due < s.ui_schedule.directory_patch_due)
            s.ui_schedule.directory_patch_due = patch.due;
    // One snapshot copy per folder, not per modified file.
    std::vector<std::pair<std::wstring, std::vector<fs::DirNotifyEvent>>> due_by_path;
    for (const auto& patch : due) {
        if (PathHasPendingRefresh(s, patch.path)) {
            s.store.MarkDirty(patch.path);
            continue;
        }
        fs::DirNotifyEvent event;
        event.action = FILE_ACTION_MODIFIED;
        event.name = patch.name;
        size_t group = 0;
        while (group < due_by_path.size() && due_by_path[group].first != patch.path) ++group;
        if (group == due_by_path.size())
            due_by_path.emplace_back(patch.path, std::vector<fs::DirNotifyEvent>{});
        due_by_path[group].second.push_back(std::move(event));
    }
    for (const auto& [patch_path, events] : due_by_path) {
        if (!QueueNotifiesToVisible(s, patch_path, events)) {
            s.store.MarkDirty(patch_path);
            RefreshPath(s, patch_path);
        }
        changed = true;
    }

    if (changed && s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void PollUnwatchedDirectories(AppState& s, ULONGLONG now) {
    bool changed = false;
    if (now - s.last_unc_poll >= 1000) {
        s.last_unc_poll = now;
        std::unordered_set<std::wstring> normal_paths;
        s.window_tabs.EnsureDefault();
        for (auto* pane : s.window_tabs.VisiblePanes()) {
            auto* tab = pane->ActiveTab();
            if (tab->current_path.empty() || fs::IsVirtualPath(tab->current_path)) continue;
            if (!tab->FlatView()) normal_paths.insert(tab->current_path);
            else if (!tab->pending_generation && !s.flat_watches.Armed(tab->current_path)) {
                RefreshFlatListing(s, *tab);
                changed = true;
            }
        }
        for (const auto& path : normal_paths) {
            if (s.watches.Armed(path) || PathHasPendingRefresh(s, path)) continue;
            RefreshPath(s, path);
            changed = true;
        }
    }
    if (changed && s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

static const std::wstring& NavigationReturnSource(const app::Tab& tab) {
    return IsArchiveView(tab.current_path) ? tab.archive_file : tab.current_path;
}

void RestoreNavigationReturnSelection(AppState& s, app::Tab& tab,
                                             const std::wstring& childName, bool ensure_visible) {
    if (childName.empty()) return;
    tab.pending_selected_name = childName;
    tab.pending_selected_names = { childName };
    tab.pending_ensure_selection_visible = ensure_visible;

    if (!tab.snapshot) return;
    for (int i = 0; i < static_cast<int>(tab.EntryCount()); ++i) {
        const fs::DirEntry& entry = tab.EntryAt(static_cast<size_t>(i));
        if (entry.name != childName || (!entry.is_dir && !ops::IsArchivePath(entry.name))) continue;
        tab.SelectOnly(i);
        if (ensure_visible && ActiveTab(s) == &tab) {
            EnsureRowVisible(s, tab, i);
            s.scrollTargetY = tab.scroll_y;
            s.scrollAnimating = false;
        }
        return;
    }
}

void NavigateTo(AppState& s, const std::wstring& path, ui::SurfaceMotion motion) {
    if (path == kConnectServerPath) { ShowConnectServer(s); return; }
    if (OpenSystemNetworkShortcut(s, path)) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    std::wstring normalized = fs::NormalizePath(path);
    const std::wstring returnedChild =
        app::NavigationReturnChildName(NavigationReturnSource(*tab), normalized);
    if (!tab->NavigateTo(normalized, motion)) return;
    RecordSearchHistory(s, normalized);
    StartLoadingPath(s, *tab, normalized);
    RestoreNavigationReturnSelection(s, *tab, returnedChild);
    RecordRecentOpen(s, normalized, app::PlaceItemKind::Folder);
    s.timing.first_frame_recorded = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void FocusPane(AppState& s, app::Pane* p) {
    if (!p || p == s.pane) return;
    if (s.addressSearching) HideAddressEditor(s, false);
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    if (s.filterEditing) HideFilterEditor(s, true);
    for (auto& pane : Panes(s)) pane->focused = (pane.get() == p);
    s.pane = p;
    RememberLayoutFocus(s);
    s.scrollTargetY = p->view.scroll_y;
    s.scrollAnimating = false;
    SyncVisibleWatches(s);
    QueueSnapshotValidation(s, p->view);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ApplyLayoutPreset(AppState& s, app::LayoutPreset preset) {
    const auto* source = ActiveTab(s);
    if (IsSettingsTab(source) && preset != app::LayoutPreset::Single) return;
    auto& layout = LiveLayout(s);
    const size_t n = app::LayoutPresetCount(preset);
    if (layout.panes.size() < n) {
        const auto path = source && !source->current_path.empty()
            ? source->current_path : pulse::path::DefaultNavigationRoot();
        while (layout.panes.size() < n) {
            auto& pane = *layout.panes.emplace_back(std::make_unique<app::Pane>());
            pane.NewTab(path, source);
            StartLoadingPath(s, pane.view, path);
        }
    }
    layout.layout = preset;
    const auto used = app::RebuildLayoutRoot(layout);
    s.hitTestVmValid = false;
    s.splitterNodes.clear();
    if (s.splitterDragging) {
        s.splitterDragging = false;
        s.splitterDragIndex = -1;
        if (GetCapture() == s.hwnd) ReleaseCapture();
    }
    ResetInvalidPaneTools(s);
    const auto visible = [&](app::Pane* pane) { return std::find(used.begin(), used.end(), pane) != used.end(); };
    if (!visible(s.pane)) FocusPane(s, used.front());
    if (s.targetPane && !visible(s.targetPane)) {
        s.targetPane = nullptr;
        for (auto& pane : layout.panes) pane->target = false;
    }
    SyncVisibleWatches(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void TransferToTarget(AppState& s, bool move) {
    if(DeferContentSelection(s,[=](AppState& v){TransferToTarget(v,move);})) return;
    app::Tab* src = ActiveTab(s);
    if (!src || !s.targetPane || s.targetPane == s.pane) return;
    app::Tab* dst = s.targetPane->ActiveTab();
    if (!dst || dst->current_path.empty() || fs::IsVirtualPath(dst->current_path) || dst->net_readonly) return;
    std::vector<std::wstring> paths = SelectedFullPaths(*src);
    if (paths.empty() || std::any_of(paths.begin(), paths.end(), path::IsDriveRootPath)) return;
    ops::OpRequest req;
    req.type = move ? ops::OpType::Move : ops::OpType::Copy;
    req.dest_dir = dst->current_path;
    req.sources = std::move(paths);
    if (move) s.cutSelection.Clear();
    SubmitWithConflictResolution(s, std::move(req));
}

void CycleFocus(AppState& s) {
    if (!Root(s)) return;
    std::vector<app::Pane*> vis;
    Root(s)->CollectPanes(vis);
    if (vis.size() < 2) return;
    int i = 0;
    for (; i < static_cast<int>(vis.size()); ++i) if (vis[static_cast<size_t>(i)] == s.pane) break;
    FocusPane(s, vis[static_cast<size_t>((i + 1) % static_cast<int>(vis.size()))]);
}

void MarkTargetPane(AppState& s) {
    if (!s.pane) return;
    s.targetPane = s.pane;
    for (auto& p : Panes(s)) p->target = (p.get() == s.pane);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}
void SortBy(AppState& s, ui::SortColumn col, bool extend) {
    const app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (extend) {
        std::wstring kind;
        app::ParsePulsePath(tab->current_path, &kind, nullptr);
        extend = !tab->content_results && !tab->search_content_active &&
            kind != L"search" && kind != L"saved-search" && kind != L"changes" && kind != L"networks";
    }
    auto primary = tab->sort_column;
    auto direction = tab->sort_direction;
    auto secondary = tab->secondary_sort;
    ui::ApplyHeaderSort(primary, direction, secondary, col, extend);
    SetSort(s, primary, direction, secondary);
}
void RememberFolderColumns(AppState& s, const app::Tab& tab) {
    const bool widths = s.appPrefs.folder_views.SetColumns(tab.current_path, tab.details_column_dividers);
    const bool layout = s.appPrefs.folder_views.SetColumnLayout(tab.current_path, tab.details_columns);
    if (widths || layout) s.appPrefs.ScheduleSave(GetTickCount64());
}

void SetGroup(AppState& s, ui::GroupMode mode, ui::SortDirection direction) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || fs::IsVirtualPath(tab->current_path) ||
        static_cast<unsigned>(mode) > static_cast<unsigned>(ui::GroupMode::Size) ||
        (direction != ui::SortDirection::Asc && direction != ui::SortDirection::Desc)) return;
    if (!tab->FlatView() && s.appPrefs.folder_views.SetGroup(tab->current_path, mode, direction))
        s.appPrefs.ScheduleSave(GetTickCount64());
    if (tab->group_mode == mode && tab->group_direction == direction) return;
    if (tab->group_mode != mode) tab->file_groups.Reset();
    tab->group_mode = mode;
    tab->group_direction = direction;
    ++tab->view_generation;
    tab->scroll_y = 0.0f;
    s.scrollTargetY = 0.0f;
    s.scrollAnimating = false;
    if (tab->selected_index >= 0) {
        EnsureRowVisible(s, *tab, tab->selected_index);
        s.scrollTargetY = tab->scroll_y;
        if (tab->pending_view_projection)
            tab->projection_reveal_selection = {tab->selection_revision, tab->scroll_y};
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void SetSort(AppState& s, ui::SortColumn col, ui::SortDirection direction, model::SecondarySort secondary) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    std::wstring kind;
    if (app::ParsePulsePath(tab->current_path, &kind, nullptr) &&
        (kind == L"starred" || kind == L"recent")) {
        return;
    }
    const bool was_relevance = tab->search_relevance;
    tab->search_relevance = false;
    if (!tab->FlatView() && s.appPrefs.folder_views.SetSort(tab->current_path, col, direction, secondary))
        s.appPrefs.ScheduleSave(GetTickCount64());
    if (!was_relevance && tab->sort_column == col && tab->sort_direction == direction &&
        tab->secondary_sort == secondary) return;
    if (tab->group_mode == ui::GroupMode::Auto && col != ui::SortColumn::Mtime)
        tab->file_groups.Reset();
    tab->sort_column = col;
    tab->sort_direction = direction;
    tab->secondary_sort = secondary;
    if(tab->content_results) {
        if(tab->selected_index>=0 && static_cast<size_t>(tab->selected_index)<tab->EntryCount())
            tab->search_preserve_selection=tab->EntryAt(static_cast<size_t>(tab->selected_index)).full_path;
        tab->ClearSelection();
        index::ContentSearchRequest order;
        ConfigureContentSort(*tab,order);
        tab->content_sort_override=true;
        tab->content_results->SetSort(order.sort,order.sort_desc);
        RefreshContentResults(s);
    } else if (tab->search_content_active) {
        // Apply the chosen order when the first result store arrives.
        tab->content_sort_override = true;
    } else if (tab->FlatView() && (!tab->snapshot || tab->pending_generation)) {
        RefreshFlatListing(s, *tab, true);
    } else if (tab->snapshot && !fs::IsVirtualPath(tab->current_path) && tab->archive_file.empty()) {
        CaptureListingSelection(*tab);
        tab->PrepareEntryRefresh(true);
        const auto shared_generation = SharedListingRequest(s, *tab, tab->current_path).first;
        const auto generation = shared_generation ? shared_generation : s.worker.Project(
            tab->current_path, tab->snapshot, col, direction,
            app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode), tab->FlatView() ? tab->network_identity : 0,
            secondary);
        CancelUnsharedListing(s, *tab);
        tab->pending_generation = AdmitListingRequest(s, *tab, generation);
        if (const auto refresh = s.explicit_entry_refreshes.find(tab); refresh != s.explicit_entry_refreshes.end())
            refresh->second.generation = tab->pending_generation;
        ++tab->view_generation;
        SyncColumnStrips(s);
    } else RefreshActiveTab(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}
void OpenSelected(AppState& s) {
    if(DeferContentSelection(s,[=](AppState& v){OpenSelected(v);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot) return;
    const auto selected = tab->SelectedIndices();
    if (selected.size() == 1) {
        const auto& row = tab->EntryAt(static_cast<size_t>(selected.front()));
        if (fs::IsLibraryPath(row.full_path)) {
            NavigateTo(s, row.full_path, ui::SurfaceMotion::Forward);
            return;
        }
    }
    if (std::any_of(selected.begin(), selected.end(), [&](int index) {
            return fs::IsShellItemEntry(tab->EntryAt(static_cast<size_t>(index)));
        })) {
        std::vector<std::wstring> ids;
        for (const auto index : selected) {
            const auto& row = tab->EntryAt(static_cast<size_t>(index));
            if (!row.shell_id.empty()) ids.push_back(row.shell_id);
            else if (!row.is_dir) ids.push_back(EntryFullPath(*tab, index));
        }
        app::QueueDeviceOperation(s, L"open", std::move(ids));
        return;
    }
    if (app::HasDeviceSelection(*tab)) {
        if (tab->SelectedCount() == 1) {
            const auto& row = tab->EntryAt(static_cast<size_t>(tab->SelectedIndices().front()));
            if (row.pc_device) {
                const auto where = fs::ParseDevicePath(row.full_path);
                if (where) for (const auto& device : app::DeviceRegistry::Instance().Devices())
                    if (device.key == where->device) { NavigateTo(s, fs::DeviceOpenTarget(device), ui::SurfaceMotion::Forward); return; }
            }
            if (row.is_dir) { NavigateTo(s, row.full_path, ui::SurfaceMotion::Forward); return; }
        }
        app::QueueDeviceOperation(s, L"open", app::DeviceSelectedIds(*tab));
        return;
    }
    if (OpenArchiveSelection(s)) return;
    if (IsRecycleTab(tab)) {
        RestoreSelected(s);
        return;
    }
    std::wstring virtual_kind;
    app::ParsePulsePath(tab->current_path, &virtual_kind, nullptr);
    const auto motion = virtual_kind == L"search" || virtual_kind == L"saved-search"
        ? ui::SurfaceMotion::Fade : ui::SurfaceMotion::Forward;
    const auto indices = tab->SelectedIndices();
    if (indices.empty()) return;
    if (indices.size() == 1) {
        const fs::DirEntry& e = tab->EntryAt(static_cast<size_t>(indices[0]));
        if (e.change_record_only) return;
        // Only follow directory links here. The Shell needs the original file
        // shortcut to preserve its arguments, working directory and show state.
        if (e.link_target_is_dir && !e.link_target.empty()) {
            NavigateTo(s, e.link_target, motion);
            return;
        }
        std::wstring full = EntryFullPath(*tab, indices[0]);
        if (full.empty()) return;
        if (fs::IsLibraryPath(std::wstring(fs::kLibraryPrefix) + full))
            NavigateTo(s, std::wstring(fs::kLibraryPrefix) + full, motion);
        else if (e.is_dir) NavigateTo(s, full, motion);
        else if (ops::IsArchivePath(full)) NavigateTo(s, ArchiveViewPath(full), motion);
        else {
            OpenFileInCurrentView(s, full);
            RecordRecentOpen(s, full, app::PlaceItemKind::File);
        }
        return;
    }
    for (int index : indices) {
        const fs::DirEntry& e = tab->EntryAt(static_cast<size_t>(index));
        if (e.change_record_only) continue;
        if (e.is_dir || (e.link_target_is_dir && !e.link_target.empty())) continue;
        std::wstring full = EntryFullPath(*tab, index);
        if (!full.empty()) {
            OpenFileInCurrentView(s, full);
            RecordRecentOpen(s, full, app::PlaceItemKind::File);
        }
    }
}

void GoUp(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (fs::IsShellNamespacePath(tab->current_path)) {
        NavigateTo(s, fs::ShellNamespaceParent(tab->current_path), ui::SurfaceMotion::Backward);
        return;
    }
    if (!fs::IsVirtualPath(tab->current_path) && !tab->back_stack.empty() &&
        fs::IsLibraryPath(tab->back_stack.top().path)) {
        NavigateTo(s, tab->back_stack.top().path, ui::SurfaceMotion::Backward);
        return;
    }
    if (app::IsDeviceTab(tab)) {
        NavigateTo(s, app::DeviceParent(tab->current_path), ui::SurfaceMotion::Backward);
        return;
    }
    if (IsRecycleTab(tab)) {
        NavigateTo(s, L"", ui::SurfaceMotion::Backward);
        return;
    }
    if (IsArchiveView(tab->current_path)) {
        NavigateTo(s, ArchiveParent(tab->current_path), ui::SurfaceMotion::Backward);
        return;
    }
    if (fs::IsVirtualPath(tab->current_path)) {
        if (tab->CanGoBack()) GoBack(s);
        return;
    }
    const std::wstring up = fs::ParentPath(tab->current_path);
    if (_wcsicmp(up.c_str(), tab->current_path.c_str()) != 0) NavigateTo(s, up, ui::SurfaceMotion::Backward);
    else if (!tab->current_path.empty()) NavigateTo(s, L"", ui::SurfaceMotion::Backward); // drive root -> This PC
}

void GoBack(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->CanGoBack()) return;
    const std::wstring from = NavigationReturnSource(*tab);
    std::wstring path = tab->GoBack();
    const bool restore_viewport = tab->pending_history_viewport.has_value();
    StartLoadingPath(s, *tab, path);
    RecordRecentOpen(s, path, app::PlaceItemKind::Folder);
    RestoreNavigationReturnSelection(
        s, *tab, app::NavigationReturnChildName(from, path), !restore_viewport);
    s.timing.first_frame_recorded = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void GoForward(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->CanGoForward()) return;
    std::wstring path = tab->GoForward();
    StartLoadingPath(s, *tab, path);
    RecordRecentOpen(s, path, app::PlaceItemKind::Folder);
    s.timing.first_frame_recorded = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool IsSettingsTab(const app::Tab* tab) {
    if (!tab) return false;
    std::wstring kind;
    return app::ParsePulsePath(tab->current_path, &kind, nullptr) && kind == L"settings";
}

std::wstring NewTabPath(const AppState& s) {
    if (s.appPrefs.new_tab_home) return app::MakeHomePath();
    const app::Tab* tab = s.pane ? s.pane->ActiveTab() : nullptr;
    if (!tab || tab->current_path.empty()) {
        const auto recent = s.places.RecentFolderPaths(1);
        return recent.empty() ? pulse::path::DefaultNavigationRoot() : recent.front();
    }
    return tab->current_path;
}

void OpenTabAt(AppState& s, const std::wstring& path) {
    RememberLayoutFocus(s);
    s.window_tabs.NewTab(path);
    BindCurrentLayout(s);
    if (app::Tab* tab = ActiveTab(s)) {
        StartLoadingPath(s, *tab, tab->current_path);
        RecordRecentOpen(s, tab->current_path, app::PlaceItemKind::Folder);
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void NewTab(AppState& s, const std::wstring& path) {
    OpenTabAt(s, path);
}

void OpenSettingsTab(AppState& s, int page) {
    CancelScrollAnimation(s);
    s.settings.SelectPage(page);
    const std::wstring path = app::MakeSettingsPath(
        app::SettingsController::PageName(s.settings.page()));
    if (page == 1) s.index.RefreshVolumesAsync();
    for (size_t i = 0; i < s.window_tabs.items.size(); ++i) {
        app::LayoutTab& layout = *s.window_tabs.items[i];
        bool found = false;
        for (auto& pane : layout.panes) {
            if (IsSettingsTab(pane->ActiveTab())) { found = true; break; }
        }
        if (!found) continue;
        SwitchTab(s, i);
        ApplyLayoutPreset(s, app::LayoutPreset::Single);
        if (app::Tab* tab = ActiveTab(s)) {
            tab->current_path = path;
            tab->virtual_title = l10n::Get(l10n::StringId::Settings);
        }
        s.settings.SelectPage(page);
        if (page == 1) s.index.RefreshVolumesAsync();
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    NewTab(s, path);
    ApplyLayoutPreset(s, app::LayoutPreset::Single);
    if (app::Tab* tab = ActiveTab(s))
        tab->virtual_title = l10n::Get(l10n::StringId::Settings);
}
void ResetLastTabToHome(AppState& s) {
    if (s.window_tabs.items.size() != 1) return;
    CancelNetworkAuthentication(s);
    NewTab(s, app::MakeHomePath());
    s.window_tabs.CloseTab(0, false);
    s.window_tabs.tab_groups.clear();
    BindCurrentLayout(s);
    s.hitTestVmValid = false;
}

void CaptureTabStripLayout(AppState& s) {
    s.hitTestVmValid = false;
    if (s.renderer.MotionEnabled() && !s.shot_high_contrast && !s.tabDrag.active &&
        s.tabTracks.empty() && s.chipTracks.empty()) {
        // Capture chrome only; strip mutations must not rebuild the folder's file rows.
        ui::WindowViewModel tabs;
        app::FillWindowTabStrip(tabs, s.window_tabs);
        tabs.show_pinned_tab_names = s.appPrefs.show_pinned_tab_names;
        s.renderer.CaptureTabCloseLayout(tabs, static_cast<float>(s.compositor.Width()));
    }
}

void CloseLayoutTab(AppState& s, size_t idx) {
    if (idx >= s.window_tabs.items.size()) return;
    if (s.window_tabs.items[idx]->pinned) return;
    CancelNetworkAuthentication(s);
    if (s.window_tabs.items.size() == 1) {
        const auto* closing = s.window_tabs.items.front().get();
        if (!ConfirmEndEmbeddedTerminal(s, *closing) || s.window_tabs.items.size() != 1 ||
            s.window_tabs.items.front().get() != closing) return;
        // Closing a tab retires its navigation even when WM_CLOSE only hides the window.
        ResetLastTabToHome(s);
        if (s.appPrefs.close_last_tab_window) PostMessageW(s.hwnd, WM_CLOSE, 0, 0);
        return;
    }
    CaptureTabStripLayout(s);
    RememberLayoutFocus(s);
    if (!s.window_tabs.CloseTab(idx)) return;
    s.hitTestVmValid = false;
    BindCurrentLayout(s);
    RevalidateVisibleFolders(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void CloseActiveTab(AppState& s) {
    CloseLayoutTab(s, s.window_tabs.active);
}

void SwitchTab(AppState& s, size_t idx) {
    if (idx >= s.window_tabs.items.size()) return;
    CancelNetworkAuthentication(s);
    if (s.addressSearching) HideAddressEditor(s, false);
    RememberLayoutFocus(s);
    s.window_tabs.SwitchTab(idx);
    BindCurrentLayout(s);
    RevalidateVisibleFolders(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool ActivateExistingFolderTab(AppState& s, const std::wstring& path) {
    if (s.window_tabs.items.empty() || path.empty()) return false;
    const std::wstring normalized = fs::NormalizePath(path);
    for (size_t i = 0; i < s.window_tabs.items.size(); ++i) {
        app::LayoutTab& layout = *s.window_tabs.items[i];
        for (auto& pane : layout.panes) {
            const app::Tab* tab = pane ? pane->ActiveTab() : nullptr;
            if (!tab || tab->current_path.empty()) continue;
            const std::wstring tab_path = fs::NormalizePath(tab->current_path);
            if (_wcsicmp(tab_path.c_str(), normalized.c_str()) != 0) continue;
            if (i != s.window_tabs.active) SwitchTab(s, i);
            FocusPane(s, pane.get());
            RecordRecentOpen(s, normalized, app::PlaceItemKind::Folder);
            return true;
        }
    }
    return false;
}

} // namespace pulse
