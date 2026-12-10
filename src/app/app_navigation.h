// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// app_navigation.h — Navigation, watches, search, and virtual places.
#pragma once
#include "../model/view_mode.h"
#include "../ui/sort_types.h"
#include "../ui/surface_motion.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace pulse {
struct AppState;
namespace app {
struct DisplayAliasSearchResult;
struct Pane;
struct Tab;
struct WorkResult;
enum class LayoutPreset;
}
namespace fs { struct DirNotifyEvent; struct UncProbeResult; }
namespace index {
struct Query;
struct SearchResult;
struct ContentSearchRequest;
struct ContentSearchUpdate;
}
namespace ui {
enum class GroupMode;
using model::ViewMode;
}

std::vector<std::wstring> CollectPanePaths(const AppState& s);
std::vector<ui::ViewMode> CollectPaneViews(const AppState& s);
int CollectFocusedPaneIndex(const AppState& s);
void ToggleWorkspacePin(AppState& s, const std::wstring& root);
bool IsUncPath(const std::wstring& p);
void PumpUncProbe(AppState& s);
void ApplyUncProbeResult(AppState& s, const fs::UncProbeResult& result);
void RequestUncProbe(AppState& s, std::wstring unc);
void ProbePinnedNetworks(AppState& s);
void WarmupUnc(AppState& s, const std::wstring& path);
std::wstring PinCandidate(AppState& s);
std::wstring ProjectSearchRoot(AppState& s);
void OpenWorkspace(AppState& s, int index);
index::Query MakeSearchPageQuery(const app::Tab& tab, const std::wstring& rest,
                                        size_t offset);
void DispatchIndexSearch(AppState& s, const index::Query& query, uint32_t id);
void RequestSearchPage(AppState& s, app::Tab& tab, const std::wstring& rest,
                              bool reset);
void ApplySearchHits(app::Tab& tab, const std::wstring& rest,
                            index::SearchResult&& result);
void ConfigureContentSort(const app::Tab& tab,index::ContentSearchRequest& request);
void RequestSavedSearch(AppState& s, app::Tab& tab, size_t saved_index);
void ApplyContentSearchUpdate(AppState& s, index::ContentSearchUpdate update);
void DeliverIndexSearchResult(AppState& s, uint32_t id,
                                     index::SearchResult&& result);
void AcceptIndexProviderResult(AppState& s, uint32_t id,
                                      index::SearchResult&& result, bool network);
void AcceptDisplayAliasSearchResult(AppState& s, app::DisplayAliasSearchResult result);
void MaybePrefetchSearchPage(AppState& s);
void CancelActiveContentSearch(AppState& s, app::Tab& tab);
void TeardownTabSearch(AppState& s, const app::Tab& tab);
enum class PathLoadReason { Navigate, RestoreSession, NetworkRetry, SearchInput, LinkedPane, FlatViewToggle };
void MarkContentSearchStopped(app::Tab& tab);
void LoadVirtualView(AppState& s, app::Tab& tab, const std::wstring& path,
                     PathLoadReason reason = PathLoadReason::Navigate);
void StartLoadingPath(AppState& s, app::Tab& tab, const std::wstring& path,
                      PathLoadReason reason = PathLoadReason::Navigate);
void ResumeTransferredTab(AppState& s, app::Tab& tab);
void CancelTransferredListing(AppState& s, const app::Tab& tab);
void ApplyWorkerResult(AppState& s, app::WorkResult& res);
void ApplyProjectedLaunchedFileSelection(AppState& s, app::Tab& tab);
void ProcessPendingResults(AppState& s);
void CaptureListingSelection(app::Tab& tab);
bool PathHasPendingRefresh(AppState& s, const std::wstring& path);
enum class RefreshReason { Explicit, Background, ShellNotification, OperationCompleted, FileChange };
void RefreshPath(AppState& s, const std::wstring& path, RefreshReason reason = RefreshReason::Background);
void RevalidateVisibleFolders(AppState& s);
void RefreshActiveTab(AppState& s, RefreshReason reason = RefreshReason::Explicit);
void ToggleFlatView(AppState& s);
void QueueSnapshotValidation(AppState& s, app::Tab& tab);
bool ApplyNotifyToVisible(AppState& s, const std::wstring& path,
                                 const fs::DirNotifyEvent& event);
void DropSizePatches(AppState& s, const std::wstring& path);
void QueueSizePatch(AppState& s, const std::wstring& path, const std::wstring& name,
                           ULONGLONG due);
void DrainDirNotifies(AppState& s);
void PollUnwatchedDirectories(AppState& s, ULONGLONG now);
void RestoreNavigationReturnSelection(AppState& s, app::Tab& tab,
                                             const std::wstring& childName, bool ensure_visible = true);
void NavigateTo(AppState& s, const std::wstring& path,
                ui::SurfaceMotion motion = ui::SurfaceMotion::Fade);
void FocusPane(AppState& s, app::Pane* p);
void ApplyLayoutPreset(AppState& s, app::LayoutPreset preset);
void TransferToTarget(AppState& s, bool move);
void CycleFocus(AppState& s);
void MarkTargetPane(AppState& s);
void SortBy(AppState& s, ui::SortColumn col);
void SetSort(AppState& s, ui::SortColumn col, ui::SortDirection direction);
void SetGroup(AppState& s, ui::GroupMode mode, ui::SortDirection direction);
void RememberFolderColumns(AppState& s, const app::Tab& tab);
void OpenSelected(AppState& s);
void GoUp(AppState& s);
void GoBack(AppState& s);
void GoForward(AppState& s);
bool IsSettingsTab(const app::Tab* tab);
std::wstring NewTabPath(const AppState& s);
// Explicit location opener: preserves empty as This PC, unlike ordinary NewTab.
void OpenTabAt(AppState& s, const std::wstring& path);
void NewTab(AppState& s, const std::wstring& path);
void OpenSettingsTab(AppState& s, int page);
void CaptureTabStripLayout(AppState& s);
void CloseLayoutTab(AppState& s, size_t idx);
void ResetLastTabToHome(AppState& s);
void CloseActiveTab(AppState& s);
void SwitchTab(AppState& s, size_t idx);
bool ActivateExistingFolderTab(AppState& s, const std::wstring& path);
} // namespace pulse
