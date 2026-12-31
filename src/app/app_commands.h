// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_commands.h — Menus, omnibar, view/split, tags, settings chrome.
#pragma once
#include "app_runtime.h"
#include "command_catalog.h"
#include "app_folder_actions.h"
#include <span>

namespace pulse {
namespace app { struct CopyPathTarget; }

app::CommandContext BuildCommandContext(AppState& s);
void OpenFileInCurrentView(AppState& s, const std::wstring& path);
bool EnsureMenu(AppState& s);
void CopySelectedPath(AppState& s);
bool HandleCopyPathMenuCommand(int command, std::span<const app::CopyPathTarget> targets, HWND owner);
void CreateNewItem(AppState& s, bool folder, bool arbitrary_file = false);
void RetryItemName(AppState& s, ops::OpRequest request);
std::wstring EditConflictingName(AppState& s, const ops::ConflictItemInfo& conflict);
void QueueTagAds(AppState& s, std::vector<app::TagAdsUpdate> updates);
std::vector<app::TagAdsUpdate> BuildTagAdsUpdates(
        const app::PlacesCatalog& places, const std::vector<std::wstring>& paths,
        bool include_descendants = false);
bool ToggleTagForSelection(AppState& s, const app::TagId& tag_id,
                                  const std::vector<std::wstring>& paths);
std::vector<uint32_t>& TagColorPalette(AppState& s);
void AppendCustomTagColor(AppState& s, uint32_t rgb);
void ShowTagPicker(AppState& s, POINT screen_pt);
void ShowCreateTagPicker(AppState& s, POINT screen_pt);
void ShowTagSidebarMenu(AppState& s, const app::TagId& tag_id, POINT screen_pt);
void DispatchMenuCommand(AppState& s, int cmd);
void ApplyWorkspacePinLabel(std::vector<ui::FluentMenuItem>& items, AppState& s);
// Raw commands; ContextMenuController applies visibility and order after Shell merging.
std::vector<ui::FluentMenuItem> BuildFinderItemMenu(
        AppState& s, bool can_undo, const std::wstring& undo_label);
std::wstring CommonExtension(const app::Tab& tab,
                                    const std::vector<int>& indices);
// Registry/COM cache key for the selection: ".ext", ":folder", ":drive", or "".
std::wstring StaticVerbKey(const app::Tab& tab, const std::vector<int>& indices);
void PrefetchStaticVerbs(AppState& s, const std::wstring& ext);
DWORD WINAPI ShellRegistryWatch(LPVOID param);
void StartShellRegistryWatch(AppState& s);
void StopShellRegistryWatch();
void SeedShellVerbCache(AppState& s);
void StartCtxQuery(AppState& s, std::vector<std::wstring> paths,
                          bool background, const std::wstring& ext);
void MaybePrefetchCtxMenu(AppState& s);
void PumpShellMenuMessages(AppState& s);
void WaitForShellMenuReady(AppState& s);
void ScheduleFolderRefresh(AppState& s);
std::vector<ui::FluentMenuItem> ExplorerMenu(
    AppState& s, const std::vector<ui::FluentMenuItem>& base);
void RefreshOpenCtxMenu(AppState& s);
bool HandleShellMenuCommand(AppState& s, int cmd);
void ShowItemContextMenu(AppState& s, POINT screen_pt);
void ShowBackgroundContextMenu(AppState& s, POINT screen_pt);
void ShowBreadcrumbMenu(AppState& s, std::wstring path, POINT screen_pt);
void ShowNewDropdown(AppState& s, D2D1_RECT_F anchor = {});
void ShowSplitDropdown(AppState& s, int pane_index = -1);
app::SidebarEntry* QuickAccessEntryForPath(AppState& s,
                                                   const std::wstring& path);
void ShowStarredBadgeEditor(AppState& s, const std::wstring& path,
                                    POINT screen_pt);
void ShowCuratedItemMenu(AppState& s, const std::wstring& path,
                                bool recent, POINT screen_pt);
void SetViewMode(AppState& s, ui::ViewMode mode, bool direct_manipulation = false);
void ShowViewDropdown(AppState& s, int pane_index);
void ShowSortDropdown(AppState& s);
void ShowGroupDropdown(AppState& s);
void ToggleFileGroup(AppState& s, int group);
void ShowToolbarMore(AppState& s);
void ShowToolbarContextMenu(AppState& s, POINT screen_pt, int command);
void ShowOmnibar(AppState& s, OmnibarMode mode);
void ShowAdvancedSearch(AppState& s, bool require_scope = false);
void ShowSearchFilterMenu(AppState& s, int chip, RECT control_rect);
void ShowRecyclePlaceMenu(AppState& s, POINT screen_pt);
// Rebuilds the sidebar model (quick access, OneDrive accounts, drives, saved
// searches). Used on startup, after a language switch, and when the volume set
// changes (a plugged-in stick, a mounted image).
void RefreshSidebarModel(AppState& s);
// Navigation-pane background menu: show or hide sections, expand or collapse them all.
void ShowSidebarSectionsMenu(AppState& s, POINT screen_pt);
// Menu for one section (header or empty space inside it): toggle its built-in
// quick-access links, fold it, or hide it. Both take a SidebarSectionId value.
void ShowSidebarSectionMenu(AppState& s, int section, POINT screen_pt);
void ToggleSidebarSection(AppState& s, int group);
void SetEverySidebarSectionCollapsed(AppState& s, bool collapsed);
void ApplyAppWindowChrome(AppState& s);
bool PickImageFile(HWND owner, std::wstring& path);
bool PickFolder(HWND owner, std::wstring& path, const wchar_t* title);
D2D1_COLOR_F ResolveAccentColor(const app::AppPrefs& prefs, bool dark = false);
void ApplyAccentFromPrefs(AppState& s);
bool SelectedQuickPreviewItem(AppState& s, ui::QuickPreviewItem& item);
void ToggleQuickPreview(AppState& s);
void EnsureQuickPreviewWindow(AppState& s);
void NavigateQuickPreview(AppState& s, int direction);
// File verb requested from inside the quick preview (WM_QUICK_PREVIEW_COMMAND).
void HandleQuickPreviewCommand(AppState& s, ui::QuickPreviewAction action, uint64_t generation);
// Keeps an open quick preview in step with the focused listing after a
// snapshot refresh or directory notification: reloads a changed file,
// re-anchors after an in-preview delete, closes when the entry is gone.
void SyncQuickPreview(AppState& s);
void ApplySettingsEffects(AppState& s, app::SettingsEffect effects);
app::SettingsTaskCompletion SettingsCompletion(HWND hwnd);
void SetThemeMode(AppState& s, int mode);
bool HandleSettingsControl(AppState& s, const ui::HitTestResult& hit);
void ToggleTheme(AppState& s);
} // namespace pulse
