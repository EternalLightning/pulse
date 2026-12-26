// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_internal.h"
#include "link_creation_tool.h"
#include "file_check_tool.h"
#include "app_file_picker.h"
#include "app_terminal.h"
#include "../ui/typography.h"
#include "../ops/terminal_process.h"
#include "../common/localization.h"
#include "about_info.h"
#include "background_window_fit.h"
#include "system_ctx_settings.h"
#include "settings_transfer_ui.h"
#include "shortcut_settings_ui.h"
#include "home_quick_access_ui.h"
#include "link_creation_tool.h"
#include <algorithm>
#include <cwctype>
#include <cmath>
#include <filesystem>

namespace pulse {
namespace {
using I=l10n::StringId;
using H=ui::HitTestResult;
ui::FluentMenuItem Item(int command,I title,bool checked=false) {
    ui::FluentMenuItem item;item.command=command;item.text=l10n::Get(title);item.checked=checked;
    return item;
}
int Popup(AppState& s,std::vector<ui::FluentMenuItem> items) {
    if(!EnsureMenu(s)) return 0;
    s.menu->SetTheme(s.darkMode,s.accentColor);
    return s.menu->TrackPopup(SettingsPopupPoint(s),std::move(items));
}
int Dropdown(AppState& s, int index, std::vector<ui::FluentMenuItem> items) {
    if(!EnsureMenu(s)) return 0;
    s.menu->SetTheme(s.darkMode,s.accentColor);
    const auto r=s.renderer.SettingsDropdownBounds(BuildVm(s,false),index,
        static_cast<float>(s.compositor.Width()),static_cast<float>(s.compositor.Height()));
    POINT corners[]={{static_cast<LONG>(std::lround(r.left)),static_cast<LONG>(std::lround(r.top))},
        {static_cast<LONG>(std::lround(r.right)),static_cast<LONG>(std::lround(r.bottom))}};
    MapWindowPoints(s.hwnd,nullptr,corners,2);
#ifdef PULSE_WITH_SELFTEST
    wchar_t snapshot[32768]{};
    if(s.isolatedTest && GetEnvironmentVariableW(L"PULSE_TEST_DROPDOWN_SHOT",snapshot,ARRAYSIZE(snapshot))) {
        s.menu->SetDropdownRect({corners[0].x,corners[0].y,corners[1].x,corners[1].y});
        for(auto& item:items) if(item.checked) item.glyph=L"\xE73E";
        s.menu->SaveDebugSnapshot(snapshot,items);
    }
#endif
    return s.menu->TrackDropdown(
        {corners[0].x,corners[0].y,corners[1].x,corners[1].y},std::move(items));
}
struct SettingDestination { I title;int page;unsigned expanded; };
constexpr SettingDestination destinations[]={
    {I::SettingsTheme,0,0},{I::SettingsThemeColor,0,0},{I::SettingsWindowEffect,0,0},
    {I::SettingsWallpaper,0,0},{I::SettingsWallpaperLook,0,0},{I::SettingsWallpaperBlur,0,0},
    {I::SettingsLanguage,0,0},{I::SettingsTextRender,0,0},
    {I::SettingsBlankClickBack,6,0},{I::SettingsShowHidden,6,0},{I::SettingsShowProtected,6,0},
    {I::SettingsFolderSort,6,0},{I::SettingsRowHeight,6,0},{I::ListSmartDate,6,0},
    {I::AutoFolderSize,6,0},
    {I::ImageFolderView,6,0},
    {I::ListZebraRows,6,0},{I::ListSizeBar,6,0},{I::SettingsShowPerformance,6,0},
    {I::SettingsNewTabHome,7,0},{I::SettingsExternalOpen,7,0},{I::VerticalTabs,7,0},{I::PinnedNames,7,0},
    {I::CloseLastTabWindow,7,0},{I::SettingsMatchBackground,7,0},{I::SettingsLockWindowSize,7,0},
    {I::SettingsDefaultManager,8,0},{I::SettingsExplorerTakeover,8,0},
    {I::SettingsFileDialogBridge,8,0},{I::SettingsFileDialogTakeover,8,0},
    {I::SettingsLaunch,8,0},
    {I::SettingsKeepRunning,8,0},{I::ConfigurationLocation,8,0},
    {I::SettingsTransfer,8,0},{I::ExportSettingsTitle,8,0},{I::ImportSettingsTitle,8,0},
    {I::TerminalPanel,9,0},{I::SettingsTerminalShell,9,0},{I::TerminalFont,9,0},{I::TerminalFontSize,9,0},
    {I::TerminalFollowDirectory,9,0},{I::SettingsStagingTray,9,0},{I::SettingsTextCompare,9,0},{I::SettingsChangeTracking,9,0},
    {I::SettingsChangeDays,9,0},
    {I::GlobalSearch,1,0},{I::GlobalSearchHotkey,10,0},{I::SearchPinyin,1,0},
    {I::ContentIndexManage,1,0},{I::IndexLocation,1,2},{I::LocalDrives,1,2},
    {I::Exclusions,1,2},{I::ServerFolders,1,2},{I::SettingsContextMenu,2,0},
    {I::SettingsDuplicates,4,0},{I::SettingsCreateLink,12,0},{I::SettingsLinkMigration,12,0},{I::SettingsFileCheck,13,0},
    {I::SettingsAboutDiagnostics,3,0},{I::SettingsSystemContextMenu,5,0},
};
std::vector<ui::FluentMenuItem> FilterSettings(const std::wstring& query) {
    std::wstring needle=query;std::transform(needle.begin(),needle.end(),needle.begin(),towlower);
    std::vector<ui::FluentMenuItem> items;
    const I pages[]={I::SettingsAppearance,I::SettingsSearchIndex,I::SettingsContextMenu,
        I::SettingsAboutDiagnostics,I::SettingsDuplicates,I::SettingsContextMenu,
        I::SettingsFileList,I::SettingsPageTabs,I::SettingsPageSystem,I::SettingsPageFileOps,
        I::Settings,I::Settings,I::SettingsNavTools,I::SettingsNavTools};
    for(size_t i=0;i<std::size(destinations);++i) {
        auto item=Item(static_cast<int>(i)+1,destinations[i].title);
        item.shortcut=destinations[i].page == 10 ? l10n::Pick(L"快捷键", L"Shortcuts") : l10n::Get(pages[destinations[i].page]);
        std::wstring haystack=item.text+L" "+item.shortcut;
        std::transform(haystack.begin(),haystack.end(),haystack.begin(),towlower);
        if(needle.empty() || haystack.find(needle)!=std::wstring::npos) items.push_back(std::move(item));
    }
    const std::wstring shortcuts = l10n::Pick(L"快捷键", L"Shortcuts");
    std::wstring shortcut_search = shortcuts;
    std::transform(shortcut_search.begin(), shortcut_search.end(), shortcut_search.begin(), towlower);
    if (needle.empty() || shortcut_search.find(needle) != std::wstring::npos) {
        ui::FluentMenuItem item; item.command = 1000; item.text = shortcuts;
        items.push_back(std::move(item));
    }
    const std::wstring quick_access = l10n::Pick(L"快捷访问", L"Quick access");
    std::wstring quick_access_search = quick_access;
    std::transform(quick_access_search.begin(), quick_access_search.end(), quick_access_search.begin(), towlower);
    if (needle.empty() || quick_access_search.find(needle) != std::wstring::npos) {
        ui::FluentMenuItem item; item.command = 1001; item.text = quick_access;
        items.push_back(std::move(item));
    }
    if(items.empty()) {auto item=Item(0,I::SettingsNoMatches);item.enabled=false;items.push_back(std::move(item));}
    return items;
}
void FindSetting(AppState& s) {
    if(!EnsureMenu(s)) return;
    s.menu->SetTheme(s.darkMode,s.accentColor);
    s.menu->SetFilterPlaceholder(l10n::Get(I::SettingsFind));
    s.menu->SetFilterMinWidth(420);
    POINT pt{static_cast<LONG>(s.compositor.Width()/2),static_cast<LONG>(s.renderer.TitleBarHeight()+20*s.scale)};
    ClientToScreen(s.hwnd,&pt);
    const int command=s.menu->TrackPopup(pt,FilterSettings(L""),FilterSettings,true);
    s.menu->SetFilterPlaceholder(L"");
    if (command == 1000) { OpenSettingsTab(s, 10); return; }
    if (command == 1001) { OpenSettingsTab(s, 11); return; }
    if(command>0 && command<=static_cast<int>(std::size(destinations))) {
        const auto& target=destinations[command-1];
        OpenSettingsTab(s,target.page);s.settingsExpanded|=target.expanded;
        // Scroll to the selected setting using the renderer's shared layout.
        auto vm=BuildVm(s,false);
        const float offset=s.renderer.SettingsDestinationOffset(vm,static_cast<int>(target.title),static_cast<float>(s.compositor.Width()),static_cast<float>(s.compositor.Height()));
        const float maximum=s.renderer.SettingsMaxScroll(vm,static_cast<float>(s.compositor.Width()),static_cast<float>(s.compositor.Height()));
        s.settings.SetScroll(offset,maximum);
    }
}
void ContentOptions(AppState& s) {
    auto config = s.contentSearch.GetConfig();
    if (config.roots.empty()) return;
    const I encodings[]={I::ContentIndexAutoEncoding,I::ContentIndexUtf8Encoding,I::ContentIndexSystemEncoding,I::ContentIndexGbEncoding};
    std::vector<ui::FluentMenuItem> items;
    for(int i=0;i<4;++i) items.push_back(Item(i+1,encodings[i],std::all_of(config.roots.begin(), config.roots.end(),
        [&](const auto& root) { return static_cast<int>(root.encoding) == i; })));
    const int command=Popup(s,std::move(items));
    if(command<1 || command>4) return;
    config=s.contentSearch.GetConfig();
    config.default_encoding=static_cast<text::Encoding>(command-1);
    for (auto& root : config.roots) root.encoding=static_cast<text::Encoding>(command-1);
    s.contentSearch.Configure(config);
}

void MatchWindowToBackground(AppState& s) {
    if (s.appPrefs.lock_window_size) return;
    const auto image = s.renderer.BackgroundImageSize(s.appPrefs.background_image);
    if (image.cx <= 0 || image.cy <= 0) return;
    MONITORINFO monitor{sizeof(monitor)};
    if (!GetMonitorInfoW(MonitorFromWindow(s.hwnd, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    if (IsZoomed(s.hwnd)) ShowWindow(s.hwnd, SW_RESTORE);
    RECT window{}, client{};
    if (!GetWindowRect(s.hwnd, &window) || !GetClientRect(s.hwnd, &client)) return;
    MINMAXINFO limits{};
    SendMessageW(s.hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
    const SIZE frame{window.right - window.left - client.right,
                     window.bottom - window.top - client.bottom};
    const auto& work = monitor.rcWork;
    const auto size = app::FitBackgroundWindowSize(image, {client.right, client.bottom}, frame,
        {limits.ptMinTrackSize.x, limits.ptMinTrackSize.y},
        {work.right - work.left, work.bottom - work.top});
    if (size.cx <= 0 || size.cy <= 0) return;
    const LONG left = std::clamp(window.left + (window.right - window.left - size.cx) / 2,
        work.left, work.right - size.cx);
    const LONG top = std::clamp(window.top + (window.bottom - window.top - size.cy) / 2,
        work.top, work.bottom - size.cy);
    SetWindowPos(s.hwnd, nullptr, left, top, size.cx, size.cy, SWP_NOZORDER | SWP_NOACTIVATE);
}
}

#ifdef PULSE_WITH_SELFTEST
bool TestSettingsFilter(const std::wstring& query,I expected) {
    const auto items=FilterSettings(query);
    for(const auto& item:items) if(item.command>0 && destinations[item.command-1].title==expected) return true;
    return false;
}
#endif

bool HandleSettingsControl(AppState& s,const H& hit) {
    switch(hit.region) {
    case H::SettingsHomeQuickAccess: HandleHomeQuickAccessSettingsAction(s, hit.index, hit.sub_index, hit.path); break;
    case H::SettingsShortcut: HandleShortcutSettingsAction(s, hit.index, hit.sub_index); break;
    case H::SettingsFileCheck: ActivateFileCheck(s, hit); break;
    case H::SettingsCreateLink: ActivateLinkCreationControl(s, hit); break;
    case H::SettingsDiagnosticsAction:
        if (hit.index < 3 || hit.index > 5) return false;
        SettingsTransferAction(s, hit.index - 3);
        break;
    case H::SettingsSysCtx: HandleSystemContextAction(s,hit.index);break;
    case H::SettingsCtxPivot: OpenSettingsTab(s,hit.index);break;
    case H::SettingsToggle: {
        if (hit.index == 39) {
            auto preferences = s.appPrefs.terminal_display;
            preferences.follow_directory = !preferences.follow_directory;
            SetEmbeddedTerminalPreferences(s, preferences);
            break;
        }
        if(hit.index<ui::kSettingsMenuFixedHit) return false;
        if(hit.index<ui::kSettingsMenuRowHit) return true;
        const auto vm=BuildVm(s,false);
        const auto rect=D2D1::RectF(0,0,static_cast<float>(s.compositor.Width()),static_cast<float>(s.compositor.Height()));
        POINT point{};GetCursorPos(&point);ScreenToClient(s.hwnd,&point);
        const float pos=static_cast<float>(vm.settings_context_tab==2 ? point.x : point.y);
        const int item=hit.index-ui::kSettingsMenuRowHit;
        const float start=s.renderer.SettingsMenuRowStart(vm,rect,item);
        if(std::isnan(start)) return true;
        s.settings.BeginMenuDrag(item,pos,pos-start);
        SetCapture(s.hwnd);
        break;
    }
    case H::SettingsWallpaper:
        if (hit.index != 2) return false;
        MatchWindowToBackground(s);
        break;
    case H::SettingsFind: FindSetting(s);break;
    case H::SettingsDisclosure: {
        if(hit.index!=0 && hit.index!=1 && (hit.index<8 || hit.index>13)) return true;
        CancelScrollAnimation(s);
        s.settingsExpanded^=1u<<hit.index;
        auto vm=BuildVm(s,false);
        const float maximum=s.renderer.SettingsMaxScroll(vm,static_cast<float>(s.compositor.Width()),static_cast<float>(s.compositor.Height()));
        s.settings.SetScroll(s.settings.scroll(),maximum);break;
    }
    case H::SettingsGlobalSearchHotkey: SetFocus(s.hwnd);s.settings.BeginGlobalSearchHotkeyCapture();break;
    case H::SettingsTheme: SetThemeMode(s,hit.index);break;
    case H::SettingsDropdown: {
        std::vector<ui::FluentMenuItem> items;
        if (hit.index == 4) {
            auto preferences = s.appPrefs.terminal_display;
            const auto fonts = ui::typography::MonospaceFamilies(s.compositor.DwriteFactory());
            items.push_back(Item(1, I::TerminalFontDefault, preferences.font_family.empty()));
            for (size_t i = 0; i < fonts.size(); ++i) {
                auto& item = items.emplace_back();
                item.command = static_cast<int>(i) + 2;
                item.text = fonts[i];
                item.checked = _wcsicmp(fonts[i].c_str(), preferences.font_family.c_str()) == 0;
            }
            const int command = Dropdown(s, hit.index, std::move(items));
            if (command > 0 && static_cast<size_t>(command - 1) <= fonts.size()) {
                preferences.font_family = command == 1 ? std::wstring{} : fonts[static_cast<size_t>(command - 2)];
                SetEmbeddedTerminalPreferences(s, preferences);
            }
        } else if (hit.index == 5) {
            using Display = model::TerminalPreferences;
            auto preferences = s.appPrefs.terminal_display;
            for (int size = Display::kMinSize; size <= Display::kMaxSize; ++size) {
                auto& item = items.emplace_back();
                item.command = size;
                item.text = std::to_wstring(size) + L" pt";
                item.checked = size == preferences.font_size;
            }
            const int command = Dropdown(s, hit.index, std::move(items));
            if (command >= Display::kMinSize && command <= Display::kMaxSize) {
                preferences.font_size = command;
                SetEmbeddedTerminalPreferences(s, preferences);
            }
        } else if (hit.index == 3) {
            const I shells[] = {I::TerminalWindowsPowerShell, I::TerminalCommandPrompt, I::TerminalPowerShell7};
            for (int i = 0; i < 3; ++i)
                items.push_back(Item(i + 1, shells[i], static_cast<int>(s.appPrefs.terminal_shell) == i));
            items.push_back(Item(4, I::TerminalChoosePwsh));
            const int command = Dropdown(s, hit.index, std::move(items));
            if (command < 1 || command > 4) break;

            auto path = s.appPrefs.terminal_pwsh_path;
            if (command == 4) {
                ui::FilePickerSpec picker;
                picker.title = l10n::Get(I::TerminalPowerShell7);
                picker.filters = {{L"pwsh.exe", L"pwsh.exe"}};
                picker.filename = L"pwsh.exe";
                if (!path.empty()) picker.initial_path = std::filesystem::path(path).parent_path().wstring();
                if (!PickPulsePath(s, s.hwnd, std::move(picker), path, ops::IsPowerShell7)) break;
            }
            const auto shell = static_cast<ops::TerminalShell>(std::min(command - 1, 2));
            const auto prior_shell = s.appPrefs.terminal_shell;
            const auto prior_path = s.appPrefs.terminal_pwsh_path;
            s.appPrefs.terminal_shell = shell;
            s.appPrefs.terminal_pwsh_path = path;
            if (!s.appPrefs.Save()) {
                s.appPrefs.terminal_shell = prior_shell;
                s.appPrefs.terminal_pwsh_path = prior_path;
                s.settings.SetError(l10n::Get(I::SettingsSystemApplySaveError));
                break;
            }
            s.settings.ClearError();
            s.core.windows.ForEach([&](HWND hwnd, AppState& window) {
                window.appPrefs.terminal_shell = shell;
                window.appPrefs.terminal_pwsh_path = path;
                InvalidateRect(hwnd, nullptr, FALSE);
            });
        } else if(hit.index==2) {
            const I labels[]={I::ExternalOpenReuse,I::ExternalOpenTab,I::ExternalOpenWindow};
            for(int i=0;i<3;++i) items.push_back(Item(i+1,labels[i],static_cast<int>(s.appPrefs.external_open_mode)==i));
            const int command=Dropdown(s,hit.index,std::move(items));
            if(command>=1 && command<=3) {
                const auto mode=static_cast<app::ExternalOpenMode>(command-1);
                s.appPrefs.external_open_mode=mode;
                s.core.windows.ForEach([&](HWND, AppState& window) {
                    window.appPrefs.external_open_mode=mode;
                    InvalidateRect(window.hwnd,nullptr,FALSE);
                });
                s.appPrefs.ScheduleSave(GetTickCount64());
            }
        } else if(hit.index==0) {
            const I labels[]={I::EffectNone,I::EffectAcrylic,I::EffectMica,I::EffectMicaAlt};
            for(int i=0;i<ui::kWindowEffectCount;++i) {
                auto item=Item(i+1,labels[i],s.appPrefs.window_effect==ui::WindowEffectId(static_cast<ui::WindowEffect>(i)));
                items.push_back(std::move(item));
            }
            int command=Dropdown(s,hit.index,std::move(items));if(command>=1 && command<=ui::kWindowEffectCount) s.settings.WindowEffect(ui::WindowEffectId(static_cast<ui::WindowEffect>(command-1)));
        } else {
            const I labels[]={I::LanguageSystem,I::LanguageZhCN,I::LanguageEnUS};const wchar_t* ids[]={L"system",L"zh-CN",L"en-US"};
            for(int i=0;i<3;++i) items.push_back(Item(i+1,labels[i],s.appPrefs.language==ids[i]));
            int command=Dropdown(s,hit.index,std::move(items));if(command>=1 && command<=3) s.settings.Language(ids[command-1]);
        }
        break;
    }
    case H::SettingsContentAction:
        if(hit.index==1 && !s.contentSearch.InstantMode()) s.contentSearch.Pause(!s.contentSearch.GetStatus().paused);
        else if(hit.index==2) ContentOptions(s);
        else if(hit.index==3 && !s.contentSearch.InstantMode() && !s.contentSearch.GetConfig().roots.empty()) s.contentSearch.Rebuild();
        break;
    case H::SettingsAboutAction:
        if(hit.index==0) {
            if(app::CopyTextToClipboard(s.hwnd,app::AboutRowsText(BuildVm(s,false).settings_about_rows)))
                s.notification_toast.Show(s.hwnd,l10n::Get(I::AboutPulse),l10n::Get(I::AboutCopied),false);
        } else if(hit.index==1) {
            s.ops.OpenWith(app::kPulseHomepage);
        } else if(hit.index==2) {
            s.ops.OpenWith(app::kPulseUpstream);
        }
        break;
    default: return false;
    }
    InvalidateRect(s.hwnd,nullptr,FALSE);return true;
}
} // namespace pulse
