// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// context_menu.h — Built-in Fluent context menu verbs (stage 1B-2).
//
// Built-in verbs only; third-party IContextMenu stays in pulse_shell and is
// out of scope for 1B-2 (plan.md §11 pit 6). Item construction is windowless
// so the console self-test can assert the verb list, hit-test and dispatch
// without a GUI.
#pragma once
#include "../ui/fluent_menu.h"
#include "../ui/view_layout.h"
#include "../ui/ui_renderer.h"
#include "context_menu_prefs.h"
#include "command_catalog.h"
#include "../index/index_types.h"
#include <optional>
#include <span>
#include <string>

namespace pulse::app {

// Command ids returned by FluentMenu::TrackPopup for the built-in verbs.
enum MenuCmd : int {
    CmdNone = 0,
    CmdOpen = 1,
    CmdCut,
    CmdCopy,
    CmdPaste,
    CmdDelete,
    CmdRename,
    CmdProperties,
    CmdOpenTerminal,
    CmdCopyPath,        // Ctrl+Shift+C
    CmdUndo,            // Ctrl+Z
    CmdNewFolder,
    CmdNewTextFile,
    CmdCopyAsPath,      // unused alias guard — keep ids stable
    CmdOpenPath,        // search results: reveal in containing folder
    CmdOpenInNewTab,    // folder: open selection in a new tab
    CmdSelectAll,
    CmdInvertSelection,
    CmdSelectWildcard,
    CmdRefresh,
    CmdFolderProperties,
    CmdSortName,
    CmdSortModified,
    CmdSortType,
    CmdSortSize,
    CmdSortPath,
    CmdSortAscending,
    CmdSortDescending,
    CmdFolderSortTop,     // 文件夹优先：始终置顶
    CmdFolderSortFollow,  // 文件夹优先：跟随排序方向
    CmdFolderSortMixed,   // 文件夹优先：与文件混排
    CmdLayoutSingle = 50,
    CmdLayoutTwoVertical,
    CmdLayoutTwoHorizontal,
    CmdLayoutThree,
    CmdLayoutFourGrid,
    CmdCopyToTarget,
    CmdMoveToTarget,
    CmdPinWorkspace,
    CmdPinNetwork,
    CmdSearchAll,           // palette: open pulse:search: as a folder
    CmdInstallFullIndex,    // palette: UAC-install PulseIndex service
    CmdSettings,            // palette / title-bar gear → settings tab
    CmdSettingsContextMenu, // 管理右键项… → 右键菜单 page
    CmdTags,
    CmdUngroupFolder = 66,
    CmdTagBase = 70,        // +0..6  Ctrl+Shift+1..7
    CmdViewBase = 80,       // + ViewModeIndex for the original eight views
    CmdPhotoViewBase = 5960, // + PhotoSize (four levels)
    CmdTabColorBase = 90,   // +0..7  tab-group color swatches
    CmdTabGroupNewTab = 98,
    CmdTabGroupUngroup,
    CmdTabGroupClose,
    CmdDetailsPanel,        // toolbar: right details panel toggle
    CmdDetailsComputeSize,  // details "更多": compute folder size in place
    CmdDetailsShellMenu,    // details "更多": open the Explorer context menu
    CmdTabNewRight,         // tab menu: new tab to the right
    CmdTabDuplicate,        // tab menu: duplicate this tab
    CmdTabPin,              // tab menu: pin/unpin toggle
    CmdTabClose,            // tab menu: close this tab
    CmdTabAddToNewGroup,    // tab menu: create a group with this tab
    CmdTabRemoveFromGroup,  // tab menu: leave the group (group survives)
    CmdTabCloseOthers,
    CmdTabCloseRight,
    CmdTabRename,
    CmdTabNameSave,
    CmdTabNameReset,
    CmdTabColorNone,
    CmdTabJoinGroupBase = 130, // + index into WindowTabs::tab_groups (clear of 98-129)
    CmdEditStarBadge = 170,
    CmdRemoveStarred,
    CmdRemoveRecent,
    CmdBatchRename,
    CmdAdvancedSearch,
    CmdRestoreRecycle,
    CmdEmptyRecycle,
    CmdOpenRecycle,
    CmdPinQuickAccess,
    CmdUnpinQuickAccess,
    CmdViewRecentChanges = 180,
    CmdColumnLayout = 181,
    CmdNewFolderWithSelection = 182,
    CmdNewFile = 183,
    CmdExtract = 184,
    CmdExtractAll = 185,
    CmdNewMenu = 186,
    CmdSelectTextCompare = 187,
    CmdCompareSelectedText = 188,
    CmdOperationCenter = 189,
    CmdGroupAuto = 190,
    CmdGroupNone,
    CmdGroupDate,
    CmdGroupType,
    CmdGroupSize,
    CmdGroupAscending = 116,
    CmdGroupDescending = 117,
    CmdCloudKeep = 196,
    CmdCloudFree = 197,
    CmdCloudDownload = 198,
    CmdCloudCancelDownload = 199,
    CmdRecentBase = 200,
    CmdCustomizeCommands = 300,
    CmdPathAliases,
    CmdSetPathAlias,
    CmdLibraries,
    CmdControlPanel,
    CmdApplications,
    CmdSplitMenu,
    CmdLinkedBrowsing = 5700,
    CmdSyncLeftToRight = 5701,
    CmdSyncRightToLeft = 5702,
    CmdSyncNewerBothWays = 5703,
    CmdDirectorySync = 5704,
    CmdCompareMetadata = 5920,
    CmdCompareContent = 5921,
    CmdCompareDifferencesOnly = 5922,
    CmdCompareSelect = 5923,
    CmdCompareClear = 5924,
    CmdIndexBase = 1000,
    CmdDisplayAlias = 5750,
    CmdTerminalPanel = 5800,
    CmdOpenShortcutLocation = 5801,
    CmdPasteShortcut = 5802,
    CmdExpandFileGroups = 5803,
    CmdCollapseFileGroups = 5804,
    CmdFlatView = 5805,
    CmdEjectDrive = 5806,
    CmdPasteAsFile = 5807,
    CmdArchiveAdd = 5810,
    CmdArchiveDelete,
    CmdArchiveOpen,
    CmdArchiveExtract,
    CmdArchiveExtractHere,
    CmdArchiveExtractFolder,
    CmdArchiveTest,
    CmdArchiveCreateZip,
    CmdArchiveCreate7z,
    CmdArchiveAdvanced,
    CmdArchiveSha256,
    CmdArchiveCrc32,
    CmdCopyFullPath = 5822,
    CmdCopyContainingFolder,
    CmdCopyFileName,
    CmdCopyFileStem,
    CmdCopyFileExtension,
    CmdNewWindow = 5830,
    CmdNewTab,
    CmdBack,
    CmdRefreshAlternate,
    CmdNewFolderAlternate,
    CmdRenameNext,
    CmdRenamePrevious,
    CmdMiddleCloseTab,
    CmdDoubleOpenWindow,
    CmdDoubleProperties,
    CmdDragHoverTab,
    CmdDeletePermanently,
    // Explorer integration (优化.md §7): registry static verbs bound to the
    // current selection (+index into the StaticVerb list) and pulse_shell
    // IContextMenu session items (+host menu id, up to 0x7FFF).
    CmdShellStaticBase = 6000,
    CmdShellComBase = 8000,
};

// One merged Explorer row (registry static verb or pulse_shell COM item),
// already mapped to its final command id. Software-owned submenus keep one
// level: command 0 + non-empty children => flyout header row.
struct ShellMenuEntry {
    int command = 0;
    std::wstring text;
    bool enabled = true;
    std::vector<ShellMenuEntry> children;
    std::wstring verb;      // canonical verb when known (registry / GetCommandString)
    bool from_com = false;  // pulse_shell IContextMenu row (vs registry static)
    std::wstring clsid;     // handler CLSID when known ("{guid}")
    std::wstring handler;   // handler display name for the settings catalog
};

struct CopyPathTarget {
    std::wstring path;
    bool directory = false;
};

void ConfigureCopyPathMenu(std::vector<ui::FluentMenuItem>& items,
                           std::span<const CopyPathTarget> targets);
std::wstring CopyPathMenuText(int command, std::span<const CopyPathTarget> targets);

// Context menu for a selected entry: common actions, navigation, file
// operations, tools, organization, properties. The controller collects Explorer rows
// into a live More options flyout after the built-in commands.
std::vector<ui::FluentMenuItem> BuildItemMenu(bool can_undo, const std::wstring& undo_label,
                                              bool folder = false);
void OrganizeItemMenu(std::vector<ui::FluentMenuItem>& items);
void RestrictDriveItemMenu(std::vector<ui::FluentMenuItem>& items, bool single_drive);
void AppendEjectDriveCommand(std::vector<ui::FluentMenuItem>& items, bool optical_drive);

struct Tab;
std::wstring TextCompareMenuPath(const Tab& tab);
void AppendTextCompareCommands(std::vector<ui::FluentMenuItem>& items,
                               bool enabled, const std::wstring& path, bool has_source);
// Uses snapshot metadata only; never probes the filesystem on the UI thread.
std::wstring TerminalMenuPath(const Tab& tab, bool background);
std::wstring RecentChangesMenuPath(const Tab& tab, bool background);
void AppendRecentChangesCommand(std::vector<ui::FluentMenuItem>& items,
                                const std::wstring& path, bool enabled);

// Appends the merged Explorer section at the very bottom: separator, then one
// row per entry. Software submenus become one-level flyout headers (children
// on FluentMenuItem); other rows stay flat. Drops duplicate command ids and
// known native Quick Access equivalents. Hard safety cap is 48; user prefs
// are applied earlier by ApplyExplorerPrefs.
void AppendShellSection(std::vector<ui::FluentMenuItem>& items,
                        const std::vector<ShellMenuEntry>& entries);

// Factory denylist + per-item overrides + compress-into-flyout + order + cap.
// Host still returns the full list; call this in the UI process.
std::vector<ShellMenuEntry> ApplyExplorerPrefs(const ContextMenuPrefs& prefs,
                                               const std::vector<ShellMenuEntry>& entries);

// Context menu for empty list space (creation / paste / terminal / undo).
std::vector<ui::FluentMenuItem> BuildBackgroundMenu(bool can_paste, bool can_undo,
                                                    const std::wstring& undo_label,
                                                    bool can_paste_shortcut = false,
                                                    bool can_paste_as_file = false);
std::vector<ui::FluentMenuItem> BuildHomeBackgroundMenu();
enum class FileGroupsMenuState { Expanded, Collapsed, Mixed };

struct BackgroundViewOptions {
    ui::ViewMode view_mode = ui::ViewMode::Details;
    ui::SortColumn sort_column = ui::SortColumn::Name;
    ui::SortDirection sort_direction = ui::SortDirection::Asc;
    model::SecondarySort secondary_sort;
    ui::GroupMode group_mode = ui::GroupMode::Auto;
    ui::SortDirection group_direction = ui::SortDirection::Desc;
    std::optional<FileGroupsMenuState> file_groups;
    int folder_sort = 0; // 0 folders first, 1 follow direction, 2 mixed
    std::optional<bool> flat_view;
    bool can_sort = true;
    bool indexed_search = false;
    bool show_path = false;
    bool filesystem = true;
};
void AppendBackgroundViewCommands(std::vector<ui::FluentMenuItem>& items,
                                  const BackgroundViewOptions& options);
std::vector<ui::FluentMenuItem> BuildSortMenu(const BackgroundViewOptions& options);
std::vector<ui::FluentMenuItem> BuildRecycleItemMenu(bool can_undo,
                                                     const std::wstring& undo_label);
std::vector<ui::FluentMenuItem> BuildRecycleBackgroundMenu(bool can_undo,
                                                           const std::wstring& undo_label,
                                                           bool can_empty);
std::vector<ui::FluentMenuItem> BuildRecyclePlaceMenu(bool can_empty);

// Toolbar "新建▾" dropdown (reuses the same FluentMenu component).
std::vector<ui::FluentMenuItem> BuildNewMenu();

std::vector<ui::FluentMenuItem> BuildBreadcrumbMenu(bool filesystem, bool drive = false,
                                                   bool optical_drive = false);

// Split-button layout presets.
std::vector<ui::FluentMenuItem> BuildSplitMenu(int current_preset, const CommandContext& context = {});
std::vector<ui::FluentMenuItem> BuildDirectorySyncMenu(const CommandContext& context);
std::vector<ui::FluentMenuItem> BuildViewMenu(ui::ViewMode current_mode,
                                              std::optional<bool> flat_view = std::nullopt,
                                              std::optional<bool> terminal_panel = std::nullopt);
std::vector<ui::FluentMenuItem> BuildGroupingMenu(ui::GroupMode mode,
                                                ui::SortDirection direction, bool enabled,
                                                std::optional<FileGroupsMenuState> state = std::nullopt);

// Ctrl+K / address omnibar: verbs + index hits + recent folders at the end.
struct OmnibarQuery {
    enum class Kind { Mixed, Command, Search, Project };
    Kind kind = Kind::Mixed;
    std::wstring needle;
    wchar_t prefix = 0;
};

OmnibarQuery ParseOmnibarQuery(const std::wstring& query, bool project_only = false);
bool LooksLikeFilesystemPath(const std::wstring& text);

std::vector<ui::FluentMenuItem> BuildCommandPalette(const std::vector<std::wstring>& recent_paths);
std::vector<ui::FluentMenuItem> BuildCommandPalette(const std::wstring& query,
                                                    const std::vector<std::wstring>& recent_paths,
                                                    const std::vector<index::Hit>& hits,
                                                    bool project_only,
                                                    size_t total = 0,
                                                    const std::wstring& current_path = {},
                                                    const CommandContext& context = {},
                                                    const model::DisplayAliasSnapshot& aliases = {});

// "base.ext", "base (2).ext", ... — first name not colliding under dir.
std::wstring UniqueChildName(const std::wstring& dir, const std::wstring& base,
                             const std::wstring& ext);

} // namespace pulse::app
