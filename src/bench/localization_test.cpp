// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/localization.h"
#include "../app/net_cache_presentation.h"

#include <cstdio>
#include <atomic>
#include <thread>

namespace {

bool Report(const char* name, bool passed) {
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", name);
    return passed;
}

} // namespace

int main(int argc, char** argv) {
    using namespace pulse::l10n;
    bool passed = true;
    if (argc == 2 && std::string_view(argv[1]) == "--picker-selection-limit") {
        Initialize(GetModuleHandleW(nullptr), L"zh-CN");
        passed &= Report("picker selection limit in Chinese",
            Get(StringId::PickerSelectionTooLarge) == L"选择的文件路径过长或过多，请减少所选文件。");
        SetLanguage(L"en-US");
        passed &= Report("picker selection limit in English",
            Get(StringId::PickerSelectionTooLarge) == L"The selection is too large. Select fewer files.");
        return passed ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--clear-filter") {
        for (const auto language : {L"zh-CN", L"en-US"}) {
            Initialize(GetModuleHandleW(nullptr), language);
            passed &= Report("empty filter recovery label follows display language",
                Get(StringId::ClearFilter) == (std::wstring_view(language) == L"zh-CN" ? L"清除筛选" : L"Clear filter"));
        }
        return passed ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--synced-features") {
        for (const auto language : {L"zh-CN", L"en-US"}) {
            Initialize(GetModuleHandleW(nullptr), language);
            bool complete = true;
            for (UINT id = IDS_DATE_LAST_WEEK_FORMAT; id <= IDS_NETWORK_DISCOVERY_OFF_DESC; ++id)
                complete &= !Get(static_cast<StringId>(id)).empty();
            passed &= Report("synced feature resources are present in display language", complete);
            const bool chinese = std::wstring_view(language) == L"zh-CN";
            passed &= Report("relative weekdays distinguish previous week in display language",
                Format(StringId::DateLastWeekFormat, chinese ? L"周五" : L"Fri") ==
                    (chinese ? L"上周五" : L"Last Fri"));
            passed &= Report("shortcut drop badge retains its separator",
                Get(StringId::DropLink).ends_with(L" "));
        }
        return passed ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--migrated") {
        constexpr UINT ranges[][2] = {
            {IDS_SYSCTX_PENDING_COUNT_FORMAT, IDS_SYSCTX_OVERVIEW_SIDE_NOTE},
            {IDS_ARCHIVE_EXTRACT_CANCELLED, IDS_TYPE_AUTOCAD_FILE},
        };
        for (const auto language : {L"zh-CN", L"en-US"}) {
            const bool chinese = std::wstring_view(language) == L"zh-CN";
            Initialize(GetModuleHandleW(nullptr), language);
            bool complete = true;
            for (const auto& range : ranges)
                for (UINT id = range[0]; id <= range[1]; ++id)
                    complete &= !Get(static_cast<StringId>(id)).empty();
            passed &= Report("migrated UI and helper resources are present in both languages", complete);
            passed &= Report("localized menu counts preserve numeric format arguments",
                Format(StringId::SysCtxOverviewCountFormat, 3, size_t{2}) ==
                    (chinese ? L"共 3 个条目，2 个场景" : L"3 entries, 2 scenes"));
            passed &= Report("localized menu titles preserve user text containing percent signs",
                Format(StringId::SysCtxPreviewHeadFormat, L"100% 项目") ==
                    (chinese ? L"右键单击「100% 项目」时" : L"Right-click on 100% 项目"));
            Initialize(nullptr, language);
            passed &= Report("shared labels and preview properties remain readable without resources",
                Get(StringId::ColumnName) == (chinese ? L"名称" : L"Name") &&
                Get(StringId::PreviewPropertyDimensions) == (chinese ? L"尺寸" : L"Dimensions") &&
                !Get(StringId::ArchiveExtractCancelled).empty());
        }
        return passed ? 0 : 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--runtime-messages") {
        Initialize(nullptr, L"zh-CN");
        const auto& held_runtime_chinese = Get(StringId::OperationUndoResultChangedFormat);
        SetLanguage(L"en-US");
        passed &= Report("generated fallback preserves held strings across language switches",
            held_runtime_chinese.starts_with(L"原项目已更改") &&
            Get(StringId::OperationUndoResultChangedFormat).starts_with(L"The original item changed"));
        Initialize(nullptr, L"en-US");
        bool fallback_complete = true;
        for (UINT id = IDS_CACHE_JUST_NOW; id <= IDS_OPERATION_STOPPED; ++id)
            fallback_complete &= !Get(static_cast<StringId>(id)).empty();
        passed &= Report("runtime errors remain readable without executable resources",
            fallback_complete && Get(StringId::Copy) == L"Copy" &&
                !Get(StringId::OperationMove).empty() && Get(StringId::StorageDefaultUnavailable) ==
                L"Could not determine the default storage directory.");
        for (const auto language : {L"zh-CN", L"en-US"}) {
            Initialize(GetModuleHandleW(nullptr), language);
            const bool chinese = std::wstring_view(language) == L"zh-CN";
            const LANGID lang = chinese ? MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_SIMPLIFIED)
                : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
            bool resources_complete = true;
            for (UINT id = IDS_CACHE_JUST_NOW; id <= IDS_OPERATION_STOPPED; ++id) {
                const HRSRC resource = FindResourceExW(GetModuleHandleW(nullptr), RT_STRING,
                    MAKEINTRESOURCEW(id / 16 + 1), lang);
                if (!resource) { resources_complete = false; continue; }
                const auto data = LoadResource(GetModuleHandleW(nullptr), resource);
                const auto* cursor = static_cast<const wchar_t*>(LockResource(data));
                if (!cursor) { resources_complete = false; continue; }
                for (UINT index = 0; index < id % 16; ++index) cursor += 1 + *cursor;
                resources_complete &= *cursor != 0 && !Get(static_cast<StringId>(id)).empty();
            }
            passed &= Report("runtime messages are embedded in both resource languages", resources_complete);
            constexpr uint64_t now = 200000;
            const struct { uint64_t age; const wchar_t* zh; const wchar_t* en; } cases[] = {
                {59, L"59 秒前", L"59 s ago"},
                {60, L"1 分钟前", L"1 min ago"},
                {3599, L"59 分钟前", L"59 min ago"},
                {3600, L"1 小时前", L"1 h ago"},
                {86399, L"23 小时前", L"23 h ago"},
                {86400, L"1 天前", L"1 d ago"},
            };
            bool ages = pulse::app::FormatCacheAge(0, now) == (chinese ? L"刚才" : L"Just now") &&
                pulse::app::FormatCacheAge(now + 1, now) == (chinese ? L"刚才" : L"Just now");
            for (const auto& item : cases)
                ages &= pulse::app::FormatCacheAge(now - item.age, now) == (chinese ? item.zh : item.en);
            passed &= Report("cache ages follow display language at unit boundaries", ages);
            const std::wstring path = L"\\\\server\\share\\" + std::wstring(9000, L'x') + L"%file.txt";
            const auto message = Format(StringId::OperationUndoResultChangedFormat, path.c_str());
            passed &= Report("localized errors preserve a complete path containing percent signs",
                message.ends_with(path) && message.starts_with(chinese
                    ? L"原项目已更改" : L"The original item changed"));
            passed &= Report("localized numeric errors preserve the system code",
                Format(StringId::StorageSaveFailedFormat, static_cast<unsigned long>(12345)).find(L"12345")
                    != std::wstring::npos);
        }
        return passed ? 0 : 1;
    }

    Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    if (argc == 2 && std::string_view(argv[1]) == "--centralized") {
        constexpr StringId centralized_ids[] = {
            StringId::ArchiveExtract, StringId::ArchiveExtractAll, StringId::ArchiveWorkerUnavailable, StringId::ArchiveExtractComplete,
            StringId::ArchiveOpenFailed, StringId::ArchivePassword, StringId::ArchiveExtractTitle, StringId::ArchiveCancelling,
            StringId::ArchiveExtracting, StringId::ArchiveDestination, StringId::ArchiveEnterPassword, StringId::ArchiveOptionalPassword,
            StringId::ArchivePickDestination, StringId::ArchiveCreateFolderPrefix, StringId::ArchiveExtractFailed, StringId::ArchiveReadFailed,
            StringId::ArchivePasswordOrDataError,
            StringId::ArchivePasswordRetryHint,
            StringId::SettingsExternalOpen, StringId::SettingsExternalOpenDesc,
            StringId::ExternalOpenReuse, StringId::ExternalOpenTab, StringId::ExternalOpenWindow,
            StringId::ExitPendingTitle, StringId::ExitPendingMessage, StringId::ExitStopTasks, StringId::ExitKeepRunning,
            StringId::ExitExiting, StringId::ExitStopping, StringId::ExitFailed, StringId::ExitWorkerFailed,
            StringId::PlaybackPlay, StringId::PlaybackPrevFrame, StringId::PlaybackNextFrame, StringId::PlaybackSteppedPrefix,
            StringId::PlaybackError, StringId::PlaybackControlUnavailable, StringId::PlaybackLoading, StringId::PlaybackScrubbing,
            StringId::PlaybackSeeking, StringId::PlaybackEnded, StringId::PlaybackFramePrefix, StringId::PlaybackPlaying,
            StringId::PlaybackPaused, StringId::LinkDestinationTitle, StringId::LinkContinue, StringId::LinkDirectoryMessage,
            StringId::LinkFileMessage, StringId::LinkHardMessage, StringId::LinkNameCountSuffix, StringId::LinkTaskScopeNote,
            StringId::LockedItemGenericMessage, StringId::ListSeparator,
        };
        for (const auto language : {L"zh-CN", L"en-US"}) {
            SetLanguage(language);
            const bool chinese = std::wstring_view(language) == L"zh-CN";
            bool complete = true;
            for (const auto id : centralized_ids)
                complete &= !Get(id).empty();
            passed &= Report("centralized UI resources are present in both languages", complete);
            passed &= Report("archive exit playback and link text follow display language",
                Get(StringId::ArchiveExtractAll) == (chinese ? L"解压全部项目" : L"Extract all") &&
                Get(StringId::ArchivePasswordOrDataError) == (chinese
                    ? L"密码错误或压缩包已损坏"
                    : L"Incorrect password or damaged archive") &&
                Get(StringId::ArchivePasswordRetryHint) == (chinese
                    ? L"密码错误或压缩包已损坏。请重新输入密码。"
                    : L"Incorrect password or damaged archive. Reenter the password.") &&
                Get(StringId::ExitStopTasks) == (chinese ? L"停止任务并退出" : L"Stop tasks and exit") &&
                Get(StringId::PlaybackNextFrame) == (chinese ? L"下一帧" : L"Next frame") &&
                Get(StringId::LinkContinue) == (chinese ? L"继续" : L"Continue"));
            passed &= Report("localized prefixes suffixes and separators preserve significant spaces",
                Get(StringId::ArchiveCreateFolderPrefix) == (chinese ? L"创建文件夹：" : L"Create folder: ") &&
                Get(StringId::PlaybackFramePrefix) == (chinese ? L"帧 " : L"Frame ") &&
                Get(StringId::LinkNameCountSuffix) == (chinese ? L" 个硬链接名称" : L" hard-link names") &&
                Get(StringId::ListSeparator) == (chinese ? L"、" : L", "));
        }
        return passed ? 0 : 1;
    }
    for (const auto language : {L"zh-CN", L"en-US"}) {
        SetLanguage(language);
        const bool chinese = std::wstring_view(language) == L"zh-CN";
        passed &= Report("new item dialog prompt and action follow display language",
            Get(StringId::CreateItemNamePrompt) ==
                (chinese ? L"输入项目名称" : L"Enter an item name") &&
            Get(StringId::CreateItemAction) == (chinese ? L"创建" : L"Create"));
    }
    if (argc == 2 && std::string_view(argv[1]) == "--new-item") return passed ? 0 : 1;
    SetLanguage(L"zh-CN");
    const auto& held_chinese = Get(StringId::TabRename);
    SetLanguage(L"en-US");
    passed &= Report("language switch preserves strings held by worker tasks",
        held_chinese == L"重命名标签页" && Get(StringId::TabRename) == L"Rename tab");
    std::atomic<bool> worker_ok{true};
    std::thread reader([&] {
        for (int i = 0; i < 1000; ++i) {
            const auto& label = Get(StringId::TabRename);
            if (label != L"重命名标签页" && label != L"Rename tab") worker_ok = false;
        }
    });
    for (int i = 0; i < 100; ++i) SetLanguage(i % 2 ? L"en-US" : L"zh-CN");
    reader.join();
    passed &= Report("worker localization remains valid during language switches", worker_ok.load());
    for (const auto language : {L"zh-CN", L"en-US"}) {
        SetLanguage(language);
        bool complete = true;
        for (UINT id = 1500; id <= 1719; ++id) {
            if ((id > 1524 && id < 1550) || (id > 1573 && id < 1600) ||
                (id > 1685 && id < 1700)) continue;
            complete &= !Get(static_cast<StringId>(id)).empty();
        }
        passed &= Report("audited menus dialogs and status strings are present", complete);
        bool search_complete = true;
        for (UINT id = IDS_SEARCH_ENH_0; id <= IDS_SEARCH_UI_1839; ++id)
            search_complete &= !Get(static_cast<StringId>(id)).empty();
        passed &= Report("search enhancement strings are present", search_complete);
        const bool chinese = std::wstring(language) == L"zh-CN";
        passed &= Report("tag and badge menus follow display language",
            Get(StringId::TagSearchHint) == (chinese ? L"搜索或新建标签…" : L"Search or create a tag…") &&
            Get(StringId::ColorRed) == (chinese ? L"红色" : L"Red") &&
            Get(StringId::EditBadge) == (chinese ? L"编辑徽章" : L"Edit badge") &&
            Get(StringId::Unstar) == (chinese ? L"取消星标" : L"Unstar"));
        wchar_t tag_message[256]{};
        const auto& tag_pattern = Get(StringId::TagDeleteUsedFormat);
        swprintf_s(tag_message, tag_pattern.c_str(), L"100% 工作", size_t{3});
        passed &= Report("tag deletion preserves user names and association count",
            std::wstring(tag_message) == (chinese
                ? L"“100% 工作”已用于 3 个项目。\n删除后将移除这些关联。"
                : L"“100% 工作” is used by 3 items.\nDeleting it will remove these associations."));
        passed &= Report("tab menu TabNewRight follows display language",
            Get(StringId::TabNewRight) == (std::wstring(language) == L"zh-CN" ? L"在右侧新建标签页" : L"New tab to the right"));
        passed &= Report("tab menu TabDuplicate follows display language",
            Get(StringId::TabDuplicate) == (std::wstring(language) == L"zh-CN" ? L"复制标签页" : L"Duplicate tab"));
        passed &= Report("tab menu TabPin follows display language",
            Get(StringId::TabPin) == (std::wstring(language) == L"zh-CN" ? L"固定标签页" : L"Pin tab"));
        passed &= Report("tab menu TabUnpin follows display language",
            Get(StringId::TabUnpin) == (std::wstring(language) == L"zh-CN" ? L"取消固定标签页" : L"Unpin tab"));
        passed &= Report("tab menu TabCreateGroup follows display language",
            Get(StringId::TabCreateGroup) == (std::wstring(language) == L"zh-CN" ? L"创建新组" : L"Create group"));
        passed &= Report("tab menu TabNewGroup follows display language",
            Get(StringId::TabNewGroup) == (std::wstring(language) == L"zh-CN" ? L"将标签页添加到新组" : L"Add tab to new group"));
        passed &= Report("tab menu TabJoinGroup follows display language",
            Get(StringId::TabJoinGroup) == (std::wstring(language) == L"zh-CN" ? L"将标签页添加到" : L"Add tab to group"));
        passed &= Report("tab menu TabUnnamedGroup follows display language",
            Get(StringId::TabUnnamedGroup) == (std::wstring(language) == L"zh-CN" ? L"(未命名组)" : L"(Unnamed group)"));
        passed &= Report("tab menu TabRemoveGroup follows display language",
            Get(StringId::TabRemoveGroup) == (std::wstring(language) == L"zh-CN" ? L"从组中移除该标签页" : L"Remove tab from group"));
        passed &= Report("tab menu TabClose follows display language",
            Get(StringId::TabClose) == (std::wstring(language) == L"zh-CN" ? L"关闭标签页" : L"Close tab"));
        passed &= Report("tab menu TabCloseOthers follows display language",
            Get(StringId::TabCloseOthers) == (std::wstring(language) == L"zh-CN" ? L"关闭其他标签页" : L"Close other tabs"));
        passed &= Report("tab menu TabCloseRight follows display language",
            Get(StringId::TabCloseRight) == (std::wstring(language) == L"zh-CN" ? L"关闭右侧标签页" : L"Close tabs to the right"));
        passed &= Report("tab menu TabGroupName follows display language",
            Get(StringId::TabGroupName) == (std::wstring(language) == L"zh-CN" ? L"标签组名称…" : L"Tab group name…"));
        passed &= Report("tab menu TabGroupNew follows display language",
            Get(StringId::TabGroupNew) == (std::wstring(language) == L"zh-CN" ? L"在组中新建标签页" : L"New tab in group"));
        passed &= Report("tab menu TabUngroup follows display language",
            Get(StringId::TabUngroup) == (std::wstring(language) == L"zh-CN" ? L"取消组合" : L"Ungroup"));
        passed &= Report("tab menu TabGroupClose follows display language",
            Get(StringId::TabGroupClose) == (std::wstring(language) == L"zh-CN" ? L"关闭分组标签页" : L"Close group"));
        passed &= Report("tab menu TabMenuSearch follows display language",
            Get(StringId::TabMenuSearch) == (std::wstring(language) == L"zh-CN" ? L"搜索命令、文件夹…" : L"Search commands, folders…"));
        passed &= Report("tab identity menu and settings labels are translated",
            !Get(StringId::PinnedNames).empty() && !Get(StringId::PinnedNamesDesc).empty() &&
            !Get(StringId::TabRename).empty() && !Get(StringId::TabNameHint).empty() &&
            !Get(StringId::TabNameSave).empty() && !Get(StringId::TabNameReset).empty() &&
            !Get(StringId::TabColor).empty() && !Get(StringId::TabColorNone).empty());
    }
    SetLanguage(L"zh-CN");
    passed &= Report("zh-CN quick access resources",
        Get(StringId::PinQuickAccess) == L"固定到快速访问" &&
        Get(StringId::UnpinQuickAccess) == L"从快速访问取消固定");
    passed &= Report("zh-CN sorting commands", Get(StringId::SortBy) == L"排序方式" &&
        Get(StringId::SortAscending) == L"升序" && Get(StringId::SortDescending) == L"降序");
    passed &= Report("zh-CN resource selection",
                     Get(StringId::Settings) == L"\u8bbe\u7f6e" &&
                     Get(StringId::PreviewLoading) == L"\u6b63\u5728\u52a0\u8f7d\u9884\u89c8..." &&
                     Get(StringId::PreviewFit) == L"\u9002\u5e94" &&
                     Get(StringId::SettingsAboutDiagnostics) == L"\u5173\u4e8e\u4e0e\u8bca\u65ad" &&
                     Get(StringId::RecycleBin) == L"\u56de\u6536\u7ad9" &&
                     Get(StringId::BatchRename) == L"\u6279\u91cf\u91cd\u547d\u540d" &&
                     Get(StringId::BatchRenameWillRename) == L"\u5c06\u6539\u540d" &&
                     Get(StringId::InvertSelection) == L"\u53cd\u9009" &&
                     Get(StringId::SettingsDuplicates) == L"\u91cd\u590d\u6587\u4ef6" &&
                     Get(StringId::DupScan) == L"\u626b\u63cf" &&
                     Get(StringId::DupMinSize) == L"\u6700\u5c0f\u5927\u5c0f" &&
                     Get(StringId::PinWorkspace) == L"固定到工作区" &&
                     Get(StringId::UnpinWorkspace) == L"\u53d6\u6d88\u5de5\u4f5c\u533a" &&
                     Get(StringId::AdvancedSearch) == L"\u9ad8\u7ea7\u641c\u7d22" &&
                     Get(StringId::KindCustom) == L"\u6307\u5b9a\u6269\u5c55\u540d" &&
                     Get(StringId::OpEmptying) == L"\u6b63\u5728\u6e05\u7a7a\u56de\u6536\u7ad9" &&
                     Get(StringId::StatusHintIdle) ==
                         L"空格 预览    Ctrl+F 筛选    Ctrl+K 搜索" &&
                     Get(StringId::SettingsShowPerformance) ==
                         L"\u5728\u72b6\u6001\u680f\u663e\u793a\u6027\u80fd");
    SetLanguage(L"en-US");
    passed &= Report("en-US quick access resources",
        Get(StringId::PinQuickAccess) == L"Pin to Quick access" &&
        Get(StringId::UnpinQuickAccess) == L"Unpin from Quick access");
    passed &= Report("en-US sorting commands", Get(StringId::SortBy) == L"Sort by" &&
        Get(StringId::SortAscending) == L"Ascending" && Get(StringId::SortDescending) == L"Descending");
    passed &= Report("en-US resource selection",
                     Get(StringId::Settings) == L"Settings" &&
                     Get(StringId::PreviewFit) == L"Fit" &&
                     Get(StringId::PreviewLoading) == L"Loading preview...");
    passed &= Report("en-US main shell resources",
                     Get(StringId::SidebarQuickAccess) == L"Quick access" &&
                     Get(StringId::ColumnModified) == L"Date modified" &&
                     Get(StringId::NotSelected) == L"Nothing selected");
    passed &= Report("en-US command resources",
                     Get(StringId::TooltipCloseTab) == L"Close tab" &&
                     Get(StringId::OpenTerminalHere) == L"Open terminal here" &&
                     Get(StringId::SettingsAboutDiagnostics) == L"About & diagnostics");
    passed &= Report("en-US recycle and batch rename",
                     Get(StringId::RecycleBin) == L"Recycle Bin" &&
                     Get(StringId::BatchRename) == L"Batch rename" &&
                     Get(StringId::BatchRenameWillRename) == L"Will rename" &&
                     Get(StringId::InvertSelection) == L"Invert selection" &&
                     Get(StringId::ColumnDeleted) == L"Date deleted" &&
                     Get(StringId::SettingsDuplicates) == L"Duplicate files" &&
                     Get(StringId::DupDeleteAllExtras) == L"Delete all extras" &&
                     Get(StringId::PinWorkspace) == L"Pin as workspace" &&
                     Get(StringId::UnpinWorkspace) == L"Unpin workspace" &&
                     Get(StringId::AdvancedSearch) == L"Advanced search" &&
                     Get(StringId::KindCustom) == L"Custom extension" &&
                     Get(StringId::OpEmptying) == L"Emptying Recycle Bin" &&
                     Get(StringId::OpPause) == L"Pause" &&
                     Get(StringId::StatusHintIdle) ==
                         L"Space Preview    Ctrl+F Filter    Ctrl+K Search" &&
                     Get(StringId::SettingsShowPerformance) ==
                         L"Show performance in the status bar");
    passed &= Report("stable language identifiers",
                     IsLanguageId(L"system") && IsLanguageId(L"zh-CN") &&
                     IsLanguageId(L"en-US") && !IsLanguageId(L"english") &&
                     std::wstring(LanguageId(Language::EnUS)) == L"en-US");
    SetLanguage(L"system");
    passed &= Report("system language resolves to a shipped locale",
                     effective_language() == Language::ZhCN ||
                     effective_language() == Language::EnUS);
    std::printf("\n== localization tests: %s ==\n", passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
