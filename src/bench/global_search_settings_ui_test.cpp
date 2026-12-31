// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/app_internal.h"
#include "../app/app_commands.h"
#include "../ui/ui_renderer_internal.h"
#include <filesystem>
#include <iostream>
#include "interaction_feedback_cases.h"
#include "content_search_fixture.h"
#include "shortcut_settings_checks.h"
#include "settings_menu_interaction_checks.h"
#include <thread>

int main(int argc, char** argv) {
    const bool maintenance_only = argc == 2 && std::string_view(argv[1]) == "--maintenance";
    using namespace pulse;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    int failures = 0;
    auto check = [&](bool ok, const char* label) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << std::endl;
        if (!ok) ++failures;
    };
    bench::ContentSearchFixture fixture;
    const bool preview_only = argc == 2 && std::string_view(argv[1]) == "--preview-target";
    if (preview_only && !fixture.Initialize(L"../bench_data", L"preview-target")) return 2;
    const bool menus_only = argc == 2 && std::string_view(argv[1]) == "--menu-interactions";
    if (menus_only && !fixture.Initialize(L"../bench_data", L"settings-menu")) return 2;
    if (maintenance_only && !fixture.Initialize(L"../bench_data", L"encoding-dropdown")) return 2;
    if (argc == 2 && std::string_view(argv[1]) == "--shortcuts-only") {
        if (!fixture.Initialize(L"../bench_data", L"shortcuts")) return 2;
        bench::RunShortcutSettingsChecks(fixture.Root(), check);
        CoUninitialize();
        return failures ? 1 : 0;
    }
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = false;
    s.ctxMenuPrefs.persist = false;
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"PulseGlobalSearchSettingsFixture";
    RegisterClassW(&wc);
    s.hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 1100, 900, nullptr, nullptr, wc.hInstance, nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) return 2;
    s.renderer.SetCompositor(&s.compositor);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    if (preview_only) {
        auto& tab = *ActiveTab(s);
        tab.current_path = fixture.Root().wstring();
        auto entries = std::make_shared<std::vector<fs::DirEntry>>();
        for (auto name : {L"first.txt", L"second.txt"}) {
            auto& entry = entries->emplace_back();
            entry.name = name;
            entry.attrs = FILE_ATTRIBUTE_OFFLINE;
            entry.identity.value.FileId.Identifier[0] = static_cast<BYTE>(entries->size());
        }
        tab.SetSnapshot(entries);
        tab.SelectOnly(0);
        EnsureQuickPreviewWindow(s);
        ui::QuickPreviewItem first, second;
        if (!s.quickPreview.hwnd() || !SelectedQuickPreviewItem(s, first)) return 2;
        s.quickPreview.Show(first, false, ui::WindowEffect::None, true);
        const auto original = s.quickPreview.generation();
        tab.SelectOnly(1);
        if (!SelectedQuickPreviewItem(s, second)) return 2;
        s.quickPreview.Update(second);
        tab.SelectOnly(0);
        const auto revision = tab.selection_revision;
        HandleQuickPreviewCommand(s, ui::QuickPreviewAction::Rename, original);
        check(s.quickPreview.visible() && tab.selection_revision == revision,
            "a queued command cannot follow navigation to a different file");
        auto replaced = std::make_shared<std::vector<fs::DirEntry>>(*entries);
        replaced->back().identity.value.FileId.Identifier[0] = 3;
        tab.SetSnapshot(replaced);
        tab.SelectOnly(0);
        HandleQuickPreviewCommand(s, ui::QuickPreviewAction::Rename, s.quickPreview.generation());
        check(s.quickPreview.visible() && tab.selected_index == 0,
            "a different file at the same path rejects the preview command");
        s.quickPreview.Close();
    }
    if (menus_only || preview_only) {
        if (menus_only) ui::FluentMenuTestPeer::Run(s, fixture.Root(), check);
        s.watches.Stop();
        s.menu.reset();
        s.renderer.SetCompositor(nullptr);
        s.compositor.Shutdown();
        DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        CoUninitialize();
        return failures ? 1 : 0;
    }
    ActiveTab(s)->current_path = app::MakeSettingsPath(app::SettingsController::PageName(10));
    s.settings.SelectPage(10);
    s.settings.BindUi(s.appPrefs, s.ctxMenuPrefs, s.index, s.networkIndex, {});
    const auto output = std::filesystem::absolute(L"../bench_data/global-search-settings-ui");
    std::filesystem::create_directories(output);
    ui::fluent::Painter painter(&s.compositor);
    for (const auto* language : {L"zh-CN", L"en-US"}) {
        l10n::SetLanguage(language);
        for (float scale : {1.0f, 1.5f}) for (int width : {640, 720, 1100}) for (bool dark : {false, true}) {
            if (!maintenance_only && width == 640) continue;
            s.scale = scale;
            s.darkMode = dark;
            s.compositor.RecreateTextFormats(scale);
            s.renderer.SetScale(scale);
            painter.SetScale(scale);
            const auto rect = D2D1::RectF(0, 0, width*scale, 900*scale);
            s.compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
            for (int state = 0; state < 3; ++state) {
                s.appPrefs.global_search_enabled = state != 0;
                s.settings.CancelGlobalSearchHotkeyCapture();
                s.settings.SetGlobalSearchError(L"");
                if (state == 1) s.settings.BeginGlobalSearchHotkeyCapture();
                if (state == 2) s.settings.SetGlobalSearchError(l10n::Get(l10n::StringId::GlobalSearchConflict));
                auto vm = BuildVm(s, false);
                check(vm.settings_open && vm.settings_page == 10 &&
                    vm.settings_global_search_enabled == (state != 0) &&
                    vm.settings_global_search_capturing == (state == 1), "settings view model exposes global search state");
                const auto layout = ui::MakeSettingsLayout(vm, rect, scale,
                    s.renderer.TitleBarHeight(), 28*scale, &painter);
                auto index_vm = vm; index_vm.settings_page = 1;
                const auto index_layout = ui::MakeSettingsLayout(index_vm, rect, scale,
                    s.renderer.TitleBarHeight(), 28*scale, &painter);
                const auto& toggle = index_layout.global_search_row;
                const auto& row = layout.global_search_hotkey_row;
                const auto& button = layout.global_search_hotkey_button;
                auto hit = [&](const auto& r) {
                    return s.renderer.HitTest(vm, rect, (r.left+r.right)/2, (r.top+r.bottom)/2);
                };
                if (!maintenance_only) {
                    D2D1_RECT_F track{}, thumb{};
                    float maximum = 0;
                    check(s.renderer.SettingsScrollbarGeometry(vm, rect.right, rect.bottom, track, thumb, maximum) &&
                        track.left > row.right && track.right == layout.content.right - 4 * scale &&
                        hit(thumb).region == ui::HitTestResult::Scrollbar, "shortcut scrollbar aligns with its hit target");
                }
                const auto toggle_hit = s.renderer.HitTest(index_vm, rect,
                    (toggle.left+toggle.right)/2, (toggle.top+toggle.bottom)/2);
                check(toggle_hit.region == ui::HitTestResult::SettingsToggle && toggle_hit.index == 15,
                    "global search toggle has dedicated hit target");
                check(hit(button).region == ui::HitTestResult::SettingsGlobalSearchHotkey,
                    "shortcut recorder has dedicated hit target");
                check(button.top >= row.top+12*scale && button.bottom <= row.bottom &&
                    button.left >= row.left && button.right <= row.right &&
                    index_layout.global_search_hotkey_button.bottom == index_layout.global_search_hotkey_button.top,
                    "global search settings controls fit without overlap");
                auto fits = [&](const std::wstring& text, float text_width, float text_height) {
                    ui::ComPtr<IDWriteTextLayout> text_layout;
                    if (FAILED(s.compositor.DwriteFactory()->CreateTextLayout(text.c_str(), static_cast<UINT32>(text.size()),
                        s.compositor.SmallFormat(), text_width, text_height, &text_layout))) return false;
                    if (text_height > 22*scale) text_layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                    DWRITE_TEXT_METRICS metrics{};
                    return SUCCEEDED(text_layout->GetMetrics(&metrics)) && metrics.width <= text_width+1 && metrics.height <= text_height+1;
                };
                check(fits(l10n::Get(l10n::StringId::GlobalSearchDesc), toggle.right-toggle.left-126*scale, 43*scale),
                    "global search lifecycle description fits at width and DPI");
                check(index_layout.disclosure[1].top == index_layout.search_pinyin_row.bottom &&
                    index_layout.footer.bottom == 0, "maintenance follows pinyin without a status card or footer");
                auto compact = index_vm;
                compact.settings_content_folders.resize(1);
                compact.settings_content_instant = true;
                compact.settings_content_encoding = l10n::Get(l10n::StringId::ContentIndexSystemEncoding);
                auto layout_at = [&](float progress) {
                    return ui::MakeSettingsLayout(compact, rect, scale, s.renderer.TitleBarHeight(),
                        28*scale, &painter, -1, false, progress);
                };
                const auto closed = layout_at(0), half = layout_at(0.5f), opened = layout_at(1);
                check(closed.content_options.top == closed.section[1].bottom &&
                    closed.index_info.bottom == 0 && half.maintenance_clip.bottom < half.section[1].top &&
                    half.section[1].top > closed.section[1].top && half.section[1].top < opened.section[1].top,
                    "encoding follows heading and tracks clipped maintenance height");
                if (state == 2) check(index_layout.shortcut_global_error.top >= toggle.bottom &&
                    index_layout.shortcut_global_error.bottom <= index_layout.search_pinyin_row.top &&
                    index_layout.shortcut_global_error.bottom > index_layout.shortcut_global_error.top,
                    "hotkey conflict is visible next to the search toggle");
                if (state == 2) check(fits(vm.settings_global_search_error,
                    layout.shortcut_global_error.right-layout.shortcut_global_error.left,
                    layout.shortcut_global_error.bottom-layout.shortcut_global_error.top),
                    "shortcut conflict text fits its measured wrapped caption at width and DPI");
                const auto theme = ui::MakeTheme(dark, ui::HexColor(0x0078D4));
                const auto file = output/(std::wstring(language)+L"-"+std::to_wstring(width)+L"-"+
                    std::to_wstring(static_cast<int>(scale*100))+(dark ? L"-dark-" : L"-light-")+std::to_wstring(state)+L".png");
                if (!maintenance_only) {
                    s.compositor.Dc()->BeginDraw();
                    s.renderer.Render(vm, rect, theme);
                    check(SUCCEEDED(s.compositor.Dc()->EndDraw()), "global search settings render completes");
                    check(s.compositor.SaveSnapshot(file.c_str()), "global search settings screenshot saved");
                }
                if (state == 0) {
                    index_vm = compact;
                    index_vm.settings_expanded &= ~2u;
                    s.compositor.Dc()->BeginDraw();
                    s.renderer.Render(index_vm, rect, theme);
                    check(SUCCEEDED(s.compositor.Dc()->EndDraw()), "compact search settings render completes");
                    const auto& choice = closed.content_encoding_choice;
                    const auto anchor = s.renderer.SettingsDropdownBounds(index_vm, ui::kSettingsEncodingDropdown,
                        rect.right, rect.bottom);
                    const auto target = s.renderer.HitTest(index_vm, rect, (choice.left+choice.right)/2,
                        (choice.top+choice.bottom)/2);
                    check(target.region == ui::HitTestResult::SettingsDropdown && target.index == ui::kSettingsEncodingDropdown &&
                        anchor.left == choice.left && anchor.bottom == choice.bottom &&
                        (width != 640 || choice.top >= closed.content_options.top + 56*scale) &&
                        s.renderer.HitTest(index_vm, rect, closed.content_options.left+24*scale,
                            closed.content_options.top+16*scale).region != ui::HitTestResult::SettingsDropdown,
                        "encoding dropdown hit area and popup anchor match the button");
                    const auto content_file = output/(L"content-"+file.filename().wstring());
                    check(s.compositor.SaveSnapshot(content_file.c_str()), "compact search screenshot saved");
                    if (maintenance_only && width == 1100 && scale == 1 && !dark) {
                        using H = ui::HitTestResult;
                        auto frame = [&](bool expand, uint64_t now, bool motion = true) {
                            index_vm.settings_expanded = expand ? 2u : 0u;
                            s.compositor.Dc()->BeginDraw();
                            ui::InteractionFeedbackUiTest::DrawMaintenanceFrame(s.renderer, index_vm, rect, theme, now, motion);
                            if (FAILED(s.compositor.Dc()->EndDraw())) return -1.0f;
                            for (const auto& h : s.renderer.SettingsControls(index_vm, rect)) {
                                if (h.region == H::SettingsDropdown && h.index == ui::kSettingsEncodingDropdown) {
                                    const auto& r = h.control_bounds;
                                    const auto hit_row = s.renderer.HitTest(index_vm, rect,
                                        (r.left+r.right)/2, (r.top+r.bottom)/2);
                                    if (r.bottom < closed.content.bottom &&
                                        (hit_row.region != h.region || hit_row.index != h.index)) return -1.0f;
                                    return r.top;
                                }
                            }
                            return -1.0f;
                        };
                        const auto start = frame(false, 1000, false);
                        const auto full = frame(true, 1010, false);
                        check(start > 0 && full > start && frame(false, 1020, false) == start,
                            "reduced motion applies both maintenance states immediately");
                        frame(true, 1100);
                        const auto mid = frame(true, 1120);
                        const auto reversed = frame(false, 1120);
                        const auto closing = frame(false, 1160);
                        const auto end = frame(false, 1320);
                        check(start < mid && mid < full && reversed == mid && closing < mid &&
                            closing > start && end == start && !s.renderer.SurfaceAnimating(),
                            "maintenance reverses smoothly, keeps hit targets aligned and stops");
                        s.renderer.RefreshMotionPreferences();
                    }
                }
                if (maintenance_only) break;
            }
        }
    }
    if (maintenance_only) {
        if (!s.contentSearch.SetDatabasePathForTesting(fixture.DatabasePath())) return 2;
        s.contentSearch.Start(nullptr, 0, index::ContentAgentMode::Instant);
        auto wait = [](auto ready) {
            for (int i = 0; i < 300 && !ready(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            return ready();
        };
        if (!wait([&] { return s.contentSearch.ConfigurationReady(); }) || !EnsureMenu(s)) return 2;
        ActiveTab(s)->current_path = app::MakeSettingsPath(app::SettingsController::PageName(1));
        s.settings.SelectPage(1);
        s.settingsExpanded &= ~2u;
        ui::HitTestResult dropdown;
        dropdown.region = ui::HitTestResult::SettingsDropdown;
        dropdown.index = ui::kSettingsEncodingDropdown;
        auto choose = [&](int down, int key) {
            s.menu->SetHoverFirstOnOpen(true);
            for (int i = 0; i < down; ++i) PostThreadMessageW(GetCurrentThreadId(), WM_KEYDOWN, VK_DOWN, 0);
            PostThreadMessageW(GetCurrentThreadId(), WM_KEYDOWN, key, 0);
            HandleSettingsControl(s, dropdown);
        };
        choose(1, VK_RETURN);
        check(wait([&] { return s.contentSearch.GetConfig().default_encoding == text::Encoding::Utf8; }) &&
            BuildVm(s, false).settings_content_encoding == L"UTF-8", "keyboard selection sets default with no roots");
        auto config = s.contentSearch.GetConfig();
        config.roots = {{fixture.Root().wstring(), text::Encoding::Auto},
                        {(fixture.Root()/L"profile").wstring(), text::Encoding::Utf8}};
        s.contentSearch.Configure(config);
        check(wait([&] { return s.contentSearch.GetConfig().roots.size() == 2; }) &&
            BuildVm(s, false).settings_content_encoding == L"Mixed encodings", "different root encodings show mixed state");
        const auto before_cancel = s.contentSearch.GetConfig();
        choose(0, VK_ESCAPE);
        check(s.contentSearch.GetConfig() == before_cancel, "Escape preserves the current encoding selection");
        choose(3, VK_RETURN);
        check(wait([&] {
            auto current = s.contentSearch.GetConfig();
            return current.default_encoding == text::Encoding::Gb18030 && current.roots.size() == 2 &&
                current.roots[0].encoding == current.default_encoding && current.roots[1].encoding == current.default_encoding;
        }) && BuildVm(s, false).settings_content_encoding == L"GB18030", "dropdown updates both roots and visible value");
        s.contentSearch.Stop();
    }
    s.settings.ResetUi();
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
    CoUninitialize();
    return failures ? 1 : 0;
}
