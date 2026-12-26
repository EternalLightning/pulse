// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "pane_animations.h"
#include "app_internal.h"
#include "../index/content_scope.h"
#include "../index/content_search_protocol.h"
#include "search_query.h"
#include "../common/localization.h"
#include "../ui/address_search_layout.h"
#include <algorithm>
#include <cmath>

namespace pulse {

bool IsAddressSearchResults(const app::Tab* tab) {
    std::wstring kind;
    return tab && app::ParsePulsePath(tab->current_path, &kind, nullptr) && kind == L"search";
}

static std::wstring SearchOrigin(const app::Tab& tab) {
    if (tab.search_origin_valid) return tab.search_origin_path;
    auto history = tab.back_stack;
    while (!history.empty()) {
        const auto path = history.top().path;
        history.pop();
        std::wstring kind;
        if (!app::ParsePulsePath(path, &kind, nullptr) || kind != L"search") return path;
    }
    return {};
}

static void RestoreSearchDraft(app::Tab& tab) {
    if (tab.search_input_path == tab.current_path) return;
    std::wstring rest;
    app::ParsePulsePath(tab.current_path, nullptr, &rest);
    const auto spec = app::ParseSearchQuery(rest);
    tab.search_input_path = tab.current_path;
    tab.search_input_content = !spec.content.empty();
    tab.search_input_text = tab.search_input_content ? spec.content : spec.name;
    tab.search_input_current = spec.location != app::LocationScope::Indexed;
    tab.search_input_root = spec.location == app::LocationScope::CustomFolder
        ? spec.custom_folder : spec.current_folder;
    if (tab.search_input_root.empty()) {
        const auto origin = SearchOrigin(tab);
        if (!fs::IsVirtualPath(origin)) tab.search_input_root = origin;
    }
}

void SaveAddressSearchDraft(AppState& s) {
    auto* tab = ActiveTab(s);
    if (!s.addressSearching || !tab || !s.hwndAddressEdit) return;
    const int length = GetWindowTextLengthW(s.hwndAddressEdit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    text.resize(GetWindowTextW(s.hwndAddressEdit, text.data(), length + 1));
    tab->search_input_path = tab->current_path;
    tab->search_input_text = std::move(text);
    tab->search_input_root = s.addressSearchRoot;
    tab->search_input_current = s.addressSearchCurrent;
    tab->search_input_content = s.addressSearchContent;
}

void FillAddressSearchView(AppState& s, ui::WindowViewModel& vm) {
    vm.address_search_content = s.addressSearchContent;
    vm.address_search_scope_open = s.searchScopeOpen;
    vm.address_search_options_open = s.searchOptionsOpen;
    if (!s.addressSearching && s.addressSearchAnimation > 0.0f)
        vm.address_search_text = s.addressSearchClosingText;
    auto* tab = ActiveTab(s);
    if (!s.addressEditing && IsAddressSearchResults(tab)) {
        RestoreSearchDraft(*tab);
        vm.address_searching = true;
        vm.address_search_current = tab->search_input_current;
        vm.address_search_content = tab->search_input_content;
        vm.address_search_text = tab->search_input_text;
        vm.address_search_has_text = !vm.address_search_text.empty();
    }
    std::wstring root;
    bool current = false;
    if (s.addressSearching) {
        root = s.addressSearchRoot;
        current = s.addressSearchCurrent;
    } else if (tab && tab->search_input_path == tab->current_path) {
        root = tab->search_input_root;
        current = tab->search_input_current;
    } else if (tab && !fs::IsVirtualPath(tab->current_path)) {
        root = tab->current_path;
        current = true;
    }
    const auto scope = current && !root.empty() ? app::TabTitle(root) : l10n::Get(l10n::StringId::SearchScopeAll);
    vm.address_search_placeholder = l10n::Get(l10n::StringId::Search) +
        (std::wstring(l10n::LocaleName()).starts_with(L"zh") ? L"" : L" ") + scope;
}

void ExitAddressSearch(AppState& s) {
    auto* tab = ActiveTab(s);
    const bool results = IsAddressSearchResults(tab);
    const auto origin = results ? SearchOrigin(*tab) : std::wstring{};
    // Explicit cancellation must not flush a debounced query while hiding the edit.
    s.addressLiveDue = s.addressHistoryDue = 0;
    s.addressLiveContext.clear();
    s.addressHistoryPath.clear();
    s.addressSearchComposing = false;
    if (results) {
        s.pendingIndexSearches.erase(static_cast<uint32_t>(tab->pending_generation));
        CancelActiveContentSearch(s, *tab);
        tab->search_loading_more = false;
    }
    HideAddressEditor(s, false);
    if (results) NavigateTo(s, origin);
}

void ShowAddressSearch(AppState& s) {
    if (s.addressSearching && s.hwndAddressEdit) {
        SetForegroundWindow(GetAncestor(s.hwndAddressEdit, GA_ROOT));
        SetFocus(s.hwndAddressEdit);
        SendMessageW(s.hwndAddressEdit, EM_SETSEL, 0, -1);
        return;
    }
    auto* tab = ActiveTab(s);
    if (!tab) return;
    std::wstring query;
    if (IsAddressSearchResults(tab)) s.addressSearchAnimation = 1.0f;
    s.addressSearchClosingText.clear();
    if (IsAddressSearchResults(tab)) RestoreSearchDraft(*tab);
    if (tab->search_input_path == tab->current_path) {
        query = tab->search_input_text;
        s.addressSearchRoot = tab->search_input_root;
        s.addressSearchCurrent = tab->search_input_current;
        s.addressSearchContent = tab->search_input_content;
    } else {
        s.addressSearchRoot = fs::IsVirtualPath(tab->current_path) ? L"" : tab->current_path;
        s.addressSearchCurrent = !s.addressSearchRoot.empty();
        s.addressSearchContent = s.appPrefs.address_search_content;
    }
    ShowAddressEditor(s, true);
    if (!s.addressEditing || !s.hwndAddressEdit) return;
    s.addressSearching = true;
    s.addressAnimationTick = app::PaneAnimationTimeMs();
    SetWindowTextW(s.hwndAddressEdit, query.c_str());
    SendMessageW(s.hwndAddressEdit, EM_SETSEL, 0, -1);
    const auto cue = l10n::Get(s.addressSearchContent ? l10n::StringId::SearchContentHint : l10n::StringId::SearchNameHint);
    SendMessageW(s.hwndAddressEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    LayoutAddressEditor(s);
    s.compositor.SetEditOpacity(s.hwndAddressEdit, ui::AddressSearchContentOpacity(s.addressSearchAnimation));
    InvalidateRect(s.hwnd, nullptr, FALSE);
    if (query.empty() && !s.searchHistoryOpen)
        PostMessageW(s.hwnd, WM_SEARCH_HISTORY, 0, 0);
}

void SwitchAddressSearchMode(AppState& s, bool content) {
    if (!s.addressSearching) ShowAddressSearch(s);
    if (s.addressSearchContent == content) return;
    if (s.searchHistoryOpen && s.menu) s.menu->RequestDismiss();
    s.addressSearchContent = content;
    const auto& cue = l10n::Get(content ? l10n::StringId::SearchContentHint : l10n::StringId::SearchNameHint);
    SendMessageW(s.hwndAddressEdit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    QueueAddressSearch(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void QueueAddressSearch(AppState& s) {
    auto* tab = ActiveTab(s);
    if (!s.addressSearching || !tab) return;
    s.addressLiveContext = tab->current_path;
    if (s.appPrefs.address_search_current != s.addressSearchCurrent ||
        s.appPrefs.address_search_content != s.addressSearchContent) {
        s.appPrefs.address_search_current = s.addressSearchCurrent;
        s.appPrefs.address_search_content = s.addressSearchContent;
        if (!s.isolatedTest) s.appPrefs.ScheduleSave(GetTickCount64());
    }
    s.addressLiveDue = GetTickCount64() + 250;
    tab->search_allow_scan = false;
    s.addressHistoryDue = 0;
}

void FlushAddressSearch(AppState& s) {
    if (s.addressSearching && s.addressLiveDue && !s.addressSearchComposing &&
        ActiveTab(s) && ActiveTab(s)->current_path == s.addressLiveContext)
        SubmitAddressSearch(s, true);
    if (s.addressHistoryDue && ActiveTab(s) && ActiveTab(s)->current_path == s.addressHistoryPath)
        RecordSearchHistory(s, s.addressHistoryPath);
    s.addressLiveDue = s.addressHistoryDue = 0;
    s.addressSearchComposing = false;
}

void SubmitAddressSearch(AppState& s, bool live) {
    auto* tab = ActiveTab(s);
    if (!tab) return;
    const int length = GetWindowTextLengthW(s.hwndAddressEdit);
    std::wstring query(static_cast<size_t>(length) + 1, L'\0');
    query.resize(GetWindowTextW(s.hwndAddressEdit, query.data(), length + 1));
    const auto first = query.find_first_not_of(L" \t\r\n");
    s.addressLiveDue = 0;
    if (s.addressSearchComposing) return;
    if (first == std::wstring::npos) {
        s.addressHistoryDue = 0;
        s.addressHistoryPath.clear();
        if (IsAddressSearchResults(tab)) NavigateTo(s, SearchOrigin(*tab));
        return;
    } else query = query.substr(first, query.find_last_not_of(L" \t\r\n") - first + 1);
    const bool continuing = IsAddressSearchResults(tab);
    const bool restore_empty_content = tab->search_content_empty;
    tab->search_content_empty = false;
    std::wstring previous_query;
    if (continuing) app::ParsePulsePath(tab->current_path, nullptr, &previous_query);
    auto spec = continuing ? app::ParseSearchQuery(previous_query) : app::AdvancedSearchSpec{};
    if (s.addressSearchContent) {
        const bool was_content_query = !spec.content.empty();
        spec.content = query;
        if (!was_content_query) spec.name.clear();
    } else {
        spec.name = query;
        spec.content.clear();
        spec.content_exclude.clear();
    }
    spec.current_folder = s.addressSearchRoot;
    spec.custom_folder.clear();
    spec.location = s.addressSearchCurrent && !spec.current_folder.empty()
        ? app::LocationScope::CurrentFolder : app::LocationScope::Indexed;
    auto compiled_text = app::CompileSearchQuery(spec);
    const auto path = app::MakeSearchPath(compiled_text);
    if (tab->current_path == path) {
        if (restore_empty_content || (!live && tab->search_content_stopped)) {
            tab->search_input_text = query;
            RequestSearchPage(s, *tab, compiled_text, true);
        }
        if (!query.empty()) {
            if (live) {
                s.addressHistoryPath = path;
                s.addressHistoryDue = GetTickCount64() + 800;
            } else {
                s.addressHistoryDue = 0;
                RecordSearchHistory(s, path);
            }
        }
        return;
    }
    if (continuing) {
        ++tab->view_generation;
        tab->current_path = path;
    } else tab->NavigateTo(path);
    StartLoadingPath(s, *tab, path, continuing ? PathLoadReason::SearchInput : PathLoadReason::Navigate);
    if (!query.empty()) {
        if (live) {
            s.addressHistoryPath = path;
            s.addressHistoryDue = GetTickCount64() + 800;
        } else {
            s.addressHistoryDue = 0;
            RecordSearchHistory(s, path);
        }
    }
    tab->search_input_path = tab->current_path;
    tab->search_input_text = query;
    tab->search_input_root = s.addressSearchRoot;
    tab->search_input_current = s.addressSearchCurrent;
    tab->search_input_content = s.addressSearchContent;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowAddressSearchScope(AppState& s) {
    if (s.searchHistoryOpen) {
        s.searchScopePending = true;
        if (s.menu) s.menu->RequestDismiss();
        return;
    }
    if (!s.addressSearching || !EnsureMenu(s)) return;
    std::vector<ui::FluentMenuItem> items(3);
    items[0].command = 1;
    items[0].text = l10n::Get(l10n::StringId::LocationCurrent);
    items[0].enabled = !s.addressSearchRoot.empty();
    items[0].checked = s.addressSearchCurrent;
    items[0].radio = s.addressSearchCurrent;
    items[0].radio_group = true;
    items[1].command = 2;
    items[1].text = l10n::Get(l10n::StringId::LocationIndexed);
    items[1].checked = !s.addressSearchCurrent;
    items[1].radio = !s.addressSearchCurrent;
    items[1].radio_group = true;
    items[2].command = 3;
    items[2].text = l10n::Get(l10n::StringId::SearchChooseScope);
    const auto layout = ui::LayoutAddressSearch(
        s.renderer.SearchBarRect(static_cast<float>(s.compositor.Width())), s.scale);
    POINT anchor{static_cast<LONG>(layout.scope.left), static_cast<LONG>(layout.scope.bottom)};
    RECT toggle{static_cast<LONG>(layout.scope.left), static_cast<LONG>(layout.scope.top),
                static_cast<LONG>(layout.scope.right), static_cast<LONG>(layout.scope.bottom)};
    MapWindowPoints(s.hwnd, nullptr, reinterpret_cast<POINT*>(&toggle), 2);
    s.menu->SetToggleRect(toggle);
    ClientToScreen(s.hwnd, &anchor);
    anchor.x -= ui::FluentMenu::kShadowMargin;
    anchor.y += static_cast<LONG>(4 * s.scale) - ui::FluentMenu::kShadowMargin;
    s.addressIgnoreKillFocus = true;
    s.searchScopeOpen = true;
    InvalidateRect(s.hwnd, nullptr, FALSE);
    const int command = s.menu->TrackToolbarPopup(anchor, std::move(items));
    s.searchScopeOpen = false;
    if (command == 3) {
        std::wstring chosen;
        if (PickFolder(s.hwnd, chosen, l10n::Get(l10n::StringId::SearchChooseScope).c_str())) {
            s.addressSearchRoot = chosen;
            s.addressSearchCurrent = true;
            QueueAddressSearch(s);
        }
    }
    if (command == 1 || command == 2) {
        s.addressSearchCurrent = command == 1;
        s.addressScopeAnimation = 1.0f;
        s.addressAnimationTick = app::PaneAnimationTimeMs();
        QueueAddressSearch(s);
    }
    SetForegroundWindow(GetAncestor(s.hwndAddressEdit, GA_ROOT));
    SetFocus(s.hwndAddressEdit);
    s.addressIgnoreKillFocus = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

bool TickAddressSearch(AppState& s, ULONGLONG now) {
    const bool dirty = TickAddressSearchDeadlines(s, now);
    return TickAddressSearchMaintenance(s, now) || dirty;
}

bool TickAddressSearchMaintenance(AppState& s, ULONGLONG now) {
    bool searched = false;
    if (now - s.contentStatusTick >= 750) {
        s.contentStatusTick = now;
        std::vector<index::VolumeInfo> volumes;
        std::vector<std::wstring> excluded;
        if (!s.isolatedTest && s.contentSearch.ConfigurationReady() && s.index.GetScope(volumes, excluded)) {
            const auto current = s.contentSearch.GetConfig();
            const auto shared = index::SharedContentScope(current, volumes, excluded);
            ipc::PayloadWriter old_scope, new_scope;
            index::content::PutConfig(old_scope, current);
            index::content::PutConfig(new_scope, shared);
            if (old_scope.data() != new_scope.data()) s.contentSearch.Configure(shared);
        }
        const auto status = ContentIndexStatusText(s);
        if (status != s.contentStatusText) {
            s.contentStatusText = status;
            searched = true;
        }
        const auto progress = s.contentSearch.GetStatus();
        // The client runs one query at a time. Leave revisions unconsumed while
        // busy so another tick can refresh without cancelling an active query.
        bool content_busy = false;
        ForEachPane(s, [&](app::Pane& pane) {
            if (auto* tab = pane.ActiveTab())
                content_busy |= tab->search_content_active && tab->pending_generation != 0 &&
                    tab->pending_generation == s.contentSearch.CurrentGeneration();
        });
        ForEachPane(s, [&](app::Pane& pane) {
            auto* tab = pane.ActiveTab();
            std::wstring kind, rest;
            if (tab && !tab->network_search_root.empty() && !s.networkIndex.UsesLiveSearch(tab->network_search_root)) {
                tab->network_search_root.clear();
                if (tab->banner_type == app::BannerType::Other) tab->ClearBanner();
                searched = true;
            }
            if (!tab || !app::ParsePulsePath(tab->current_path, &kind, &rest) ||
                kind != L"search" || !app::SplitSearchQueryText(rest).content.present()) return;
            if (tab->banner_type == app::BannerType::ContentIndex) {
                if (tab->search_content_active && !tab->search_allow_scan) {
                    // The query title and status bar already show live scan progress.
                    tab->ClearBanner();
                    searched = true;
                } else {
                    const auto title = l10n::Get(progress.paused ? l10n::StringId::ContentIndexPaused :
                        progress.indexing ? l10n::StringId::ContentIndexBuilding :
                        progress.error || progress.skipped_files ? l10n::StringId::ContentIndexPartial : l10n::StringId::ContentCoverageHint);
                    searched |= tab->banner_title != title || tab->banner_message != status;
                    tab->SetBannerTitle(app::BannerType::ContentIndex, title);
                    tab->banner_message = status;
                }
            }
            if (tab->search_content_stopped || tab->content_subscription_error || s.contentSearch.InstantMode() || !progress.revision || tab->search_index_revision == progress.revision ||
                content_busy || tab->search_live_generation || tab->search_content_active || tab->search_content_empty || tab->search_allow_scan ||
                s.addressLiveDue || s.renameIndex >= 0) return;
            if (tab->selected_index >= 0 &&
                static_cast<size_t>(tab->selected_index) < tab->EntryCount())
                tab->search_preserve_selection = tab->EntryAt(static_cast<size_t>(tab->selected_index)).full_path;
            RequestSearchPage(s, *tab, rest, true);
            content_busy = tab->search_content_active;
            searched = true;
        });
    }
    return searched;
}

bool TickAddressSearchDeadlines(AppState& s, ULONGLONG now) {
    bool searched = false;
    if (s.searchOptionsPending && !s.searchHistoryOpen && (!s.menu || !s.menu->IsOpen())) {
        s.searchOptionsPending = false;
        ShowSearchOptions(s);
        return true;
    }
    if (s.addressLiveDue && now >= s.addressLiveDue && !s.addressSearchComposing) {
        s.addressLiveDue = 0;
        if (s.addressSearching && ActiveTab(s) && ActiveTab(s)->current_path == s.addressLiveContext) {
            SubmitAddressSearch(s, true);
            searched = true;
        }
    }
    if (s.addressHistoryDue && now >= s.addressHistoryDue) {
        s.addressHistoryDue = 0;
        if (ActiveTab(s) && ActiveTab(s)->current_path == s.addressHistoryPath)
            RecordSearchHistory(s, s.addressHistoryPath);
    }
    return searched;
}

bool TickAddressSearchAnimation(AppState& s, uint64_t now) {
    const float target = s.addressSearching ? 1.0f : 0.0f;
    const float path_target = s.addressEditing && !s.addressSearching ? 1.0f : 0.0f;
    if (s.addressSearchAnimation == target && s.addressPathAnimation == path_target && s.addressScopeAnimation == 0.0f) {
        s.addressAnimationTick = 0;
        return false;
    }
    const bool animate = s.renderer.MotionEnabled() && !s.shot_high_contrast;
    const float dt = s.addressAnimationTick ? static_cast<float>(now - s.addressAnimationTick) : 16.0f;
    s.addressAnimationTick = now;
    const float blend = animate ? 1.0f - std::exp(-std::min(dt, 100.0f) / 55.0f) : 1.0f;
    const float step = animate ? std::min(dt, 100.0f) / 200.0f : 1.0f;
    s.addressSearchAnimation += std::clamp(target - s.addressSearchAnimation, -step, step);
    if (std::abs(s.addressSearchAnimation - target) < 0.005f) s.addressSearchAnimation = target;
    s.addressPathAnimation += std::clamp(path_target - s.addressPathAnimation, -step, step);
    if (std::abs(s.addressPathAnimation - path_target) < 0.005f) s.addressPathAnimation = path_target;
    if (s.addressPathAnimation == 0.0f) s.addressPathClosingText.clear();
    s.addressScopeAnimation *= 1.0f - blend;
    if (s.addressScopeAnimation < 0.005f) s.addressScopeAnimation = 0.0f;
    if (s.addressEditing && s.hwndAddressEdit) {
        LayoutAddressEditor(s);
        s.compositor.SetEditOpacity(s.hwndAddressEdit, ui::AddressSearchContentOpacity(
            s.addressSearching ? s.addressSearchAnimation : s.addressPathAnimation));
    }
    return s.addressSearchAnimation != target || s.addressPathAnimation != path_target || s.addressScopeAnimation != 0.0f;
}

} // namespace pulse
