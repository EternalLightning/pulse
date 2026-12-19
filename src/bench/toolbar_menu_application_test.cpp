// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../app/app_terminal.h"
#include "../app/toolbar_menus.h"
#include "../app/command_customization_ui.h"
#include "../common/user_storage.h"
#include "../ui/command_icons.h"
#include "../ui/toolbar_layout.h"
#include "toolbar_customization_checks.h"
#include "shortcut_settings_checks.h"
#include <filesystem>
#include <cstdio>
#include <tuple>

namespace {
int passed = 0, failed = 0;
void Check(bool value, const char* label) {
    std::printf("[%s] %s\n", value ? "PASS" : "FAIL", label);
    value ? ++passed : ++failed;
}
bool Has(const std::vector<pulse::ui::FluentMenuItem>& items, int command) {
    return std::any_of(items.begin(), items.end(), [=](const auto& item) { return item.command == command; });
}
constexpr wchar_t kPinnedFixtureName[] = L"Pulse Pinned Program Fixture.exe";
constexpr wchar_t kPinnedFixtureMarker[] = L"pulse-program-started.marker";

void RunToolbarProgramChecks(const std::filesystem::path& root, const std::filesystem::path& executable) {
    using namespace pulse;
    namespace test = bench::toolbar_customization_checks;
    const auto fixture_dir = root / L"program-fixture";
    const auto working_dir = fixture_dir / L"working-directory";
    std::filesystem::create_directories(working_dir);
    const auto program_path = fixture_dir / kPinnedFixtureName;
    const auto marker = working_dir / kPinnedFixtureMarker;
    std::filesystem::remove(marker);
    std::filesystem::copy_file(executable, program_path, std::filesystem::copy_options::overwrite_existing);

    const int command = app::kToolbarProgramCommandFirst;
    const app::ToolbarProgram program{command, program_path.wstring()};
    auto spec = test::Spec(true);
    spec.add_program_text = L"Add program…";
    bool cancel_pick = true;
    spec.browse_program = [&](HWND) -> std::optional<ui::ToolbarCustomizationAction> {
        if (std::exchange(cancel_pick, false)) return std::nullopt;
        return ui::ToolbarCustomizationAction{command, app::ToolbarProgramLabel(program.path),
            app::kToolbarProgramGlyph, {}, ui::fluent::MenuPictogram::None, program.path};
    };
    test::Findings findings;
    const auto result = test::RunDialog(spec, false, findings, [&](HWND window, auto& output) {
        ui::ToolbarCustomizationInspection info;
        if (!test::Inspect(window, info)) { output.push_back({false, "inspect external program customization"}); return; }
        test::Click(window, info.add_program); test::Inspect(window, info);
        output.push_back({info.order == spec.order && info.add_program.right < info.cancel.left,
            "cancelling the program picker keeps the draft and the program button fits the footer"});
        test::Click(window, info.add_program); test::Inspect(window, info);
        output.push_back({info.current_selection == command && info.order == std::vector<int>{1, 2, 3, command},
            "adding a program selects the new button in the current toolbar"});
        test::Click(window, info.add_program); test::Inspect(window, info);
        output.push_back({info.order == std::vector<int>{1, 2, 3, command},
            "choosing the same program preserves a single toolbar button"});
        test::Click(window, info.remove); test::Inspect(window, info);
        output.push_back({info.order == spec.order, "the program uses the ordinary Remove button"});
        test::Click(window, info.add_program); test::Inspect(window, info);
        test::Click(window, info.up); test::Inspect(window, info);
        test::Click(window, info.primary);
    });
    for (const auto& [success, label] : findings) Check(success, label);
    Check(result.accepted && result.order == std::vector<int>{1, 2, command, 3},
        "program buttons use the ordinary reorder and save flow");

    auto owner = std::make_unique<AppState>();
    auto& s = *owner;
    s.isolatedTest = true;
    s.appPrefs.persist = false;
    s.appPrefs.auto_folder_size = false;
    s.appPrefs.toolbar_order = {app::CmdCopy, command};
    s.appPrefs.toolbar_programs = {program};
    s.window_tabs.EnsureDefault(); s.pane = s.window_tabs.Active()->FocusedPane();
    auto* tab = s.pane->ActiveTab();
    tab->current_path = working_dir.wstring();
    tab->loading = false;
    tab->SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
    const auto vm = BuildVm(s, false);
    constexpr D2D1_RECT_F bounds{0, 0, 1200, 700};
    const float sidebar = s.renderer.EffectiveSidebarWidth(bounds.right);
    const auto direct = ui::MakeToolbarLayout(bounds.right, 1, s.renderer.TitleBarHeight(), s.renderer.Margin(),
        s.renderer.NewButtonWidthPx(false), sidebar, 0, false, false, vm.toolbar_order);
    if (const auto placed = std::ranges::find_if(direct.placed_commands, [=](const auto& item) {
            return item.command == command;
        }); placed != direct.placed_commands.end()) {
        const auto hit = s.renderer.HitTest(vm, bounds, (placed->bounds.left + placed->bounds.right) / 2,
            (placed->bounds.top + placed->bounds.bottom) / 2);
        Check(hit.region == ui::HitTestResult::CustomToolbarCommand && hit.index == command &&
            hit.label == L"Pulse Pinned Program Fixture", "the toolbar button exposes its program identity and name");
    } else Check(false, "the program is placed on a wide production toolbar");
    const auto compact = ui::MakeToolbarLayout(160, 1, 44, 12, 90, 64, 0, false, false, vm.toolbar_order);
    const auto overflow = app::BuildToolbarOverflowMenu(vm.toolbar_order, compact, {}, 0, s.appPrefs.toolbar_programs);
    const auto folded = std::ranges::find_if(overflow, [=](const auto& item) { return item.command == command; });
    Check(compact.has_overflow && folded != overflow.end() && folded->enabled &&
        folded->text == L"Pulse Pinned Program Fixture" && folded->icon_path == program.path,
        "the compact toolbar overflow preserves the program name and Shell icon path");

    const HWND icon_host = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
        -30000, -30000, 1200, 700, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (icon_host && s.compositor.Init(icon_host)) {
        s.compositor.Resize(1200, 700);
        s.compositor.RecreateTextFormats(1.0f);
        s.renderer.SetCompositor(&s.compositor);
        s.renderer.SetDetailsPanelVisible(false);
        s.renderer.SetScale(1.0f);
        auto& icons = s.renderer.Caches().icons;
        const auto icon_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        bool loaded = false;
        while (!loaded && std::chrono::steady_clock::now() < icon_deadline) {
            const auto* generic = icons.BitmapFor(L"", L"program.exe", false, FILE_ATTRIBUTE_NORMAL, 18);
            const auto* exact = icons.BitmapFor(program.path, program.path, false, FILE_ATTRIBUTE_NORMAL, 18);
            loaded = exact && exact != generic;
            if (!loaded) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        Check(loaded, "the production Shell icon cache resolves a path-specific image for the pinned program");
        if (loaded) {
            auto* dc = s.compositor.Dc();
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0));
            s.renderer.Render(vm, bounds, ui::MakeTheme(false, ui::HexColor(0x0078d4)));
            Check(SUCCEEDED(dc->EndDraw()) &&
                s.compositor.SaveSnapshot((root / L"pinned-program-toolbar.png").c_str()),
                "capture the production toolbar with the pinned executable's icon");
        }
        s.renderer.SetCompositor(nullptr);
        s.compositor.Shutdown();
    } else Check(false, "create a production surface for the pinned program icon");
    if (icon_host) DestroyWindow(icon_host);

    s.ops.Start({});
    DispatchMenuCommand(s, command);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
    while (!std::filesystem::exists(marker) && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    s.ops.Stop();
    Check(std::filesystem::exists(marker), "click dispatch launches the pinned executable with the active folder as its working directory");
}
std::wstring customization_snapshot;
bool customization_captured = false;
void CALLBACK CaptureCustomization(HWND, UINT, UINT_PTR timer, DWORD) {
    HWND window = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), [](HWND candidate, LPARAM reference) -> BOOL {
        wchar_t name[80]{}; GetClassNameW(candidate, name, ARRAYSIZE(name));
        if (std::wstring_view(name) == pulse::ui::kToolbarCustomizationWindowClass) {
            *reinterpret_cast<HWND*>(reference) = candidate; return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&window));
    if (!window) return;
    KillTimer(nullptr, timer);
    customization_captured = SendMessageW(window, pulse::ui::kToolbarCustomizationSnapshotMessage, 0,
        reinterpret_cast<LPARAM>(customization_snapshot.c_str())) != 0;
    SendMessageW(window, WM_COMMAND, IDCANCEL, 0);
}
}
int main(int argc, char** argv) {
    using namespace pulse;
    wchar_t executable[32768]{};
    const DWORD executable_len = GetModuleFileNameW(nullptr, executable, ARRAYSIZE(executable));
    if (executable_len && executable_len < ARRAYSIZE(executable) &&
        std::filesystem::path(executable).filename() == kPinnedFixtureName) {
        const HANDLE marker = CreateFileW(kPinnedFixtureMarker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (marker == INVALID_HANDLE_VALUE) return 1;
        CloseHandle(marker);
        return 0;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);
    const auto root = std::filesystem::absolute(L"../bench_data/toolbar-menus-2026-11-17");
    std::filesystem::create_directories(root / L"profile");
    storage::OverrideDefaultRootForTesting((root / L"profile").wstring());
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    if (argc == 2 && std::string_view(argv[1]) == "--programs-only") {
        RunToolbarProgramChecks(root, executable);
        OleUninitialize();
        std::printf("%d passed, %d failed\n", passed, failed);
        return failed ? 1 : 0;
    }
    app::CommandContext context;
    context.filesystem_folder = true;
    app::AppPrefs preferences;
    constexpr auto old_order = LR"("toolbar_order":[186,2,3,4,6,5,7,306]})";
    Check(preferences.FromJson(std::wstring(LR"({"version":4,)") + old_order) &&
        std::ranges::equal(preferences.toolbar_order, ui::kDefaultToolbarOrder),
        "legacy default gains the details panel and display alias");
    Check(preferences.FromJson(std::wstring(LR"({"version":7,)") + old_order) &&
        preferences.toolbar_order == std::vector<int>{186, 2, 3, 4, 6, 5, 7, 306},
        "unpinning the details panel after migration survives reload");
    Check(preferences.FromJson(LR"({"version":4,"toolbar_order":[3,7,306]})") &&
        preferences.toolbar_order == std::vector<int>{app::CmdDetailsPanel, 3, 7, 306},
        "legacy custom order keeps existing buttons in order when details moves to the toolbar");
    Check(preferences.FromJson(LR"({"version":6,"toolbar_order":[3,5800,7,306]})") &&
        preferences.toolbar_order == std::vector<int>{app::CmdDetailsPanel, 3, app::CmdTerminalPanel, 7, 306},
        "migration preserves an explicitly customized terminal pin");
    Check(preferences.FromJson(LR"({"version":6,"toolbar_order":[186,5800,2,3,4,6,5750,5,7,306]})") &&
        std::ranges::equal(preferences.toolbar_order, ui::kDefaultToolbarOrder),
        "the recent default moves terminal to the layout picker switches");
    const std::array<int, 3> pane_tools{app::CmdLinkedBrowsing, app::CmdDirectorySync, app::CmdTerminalPanel};
    app::CommandContext split_context;
    split_context.side_by_side = split_context.can_link_browsing = split_context.link_browsing_on = true;
    split_context.can_sync_directories = split_context.terminal_panel_open = true;
    const auto split_tools = app::BuildToolbarOverflowMenu(pane_tools, {}, split_context, 1);
    Check(split_tools.size() == 4 && split_tools[0].enabled && split_tools[0].checked &&
        split_tools[1].enabled && split_tools[1].children.size() == 3 && split_tools[2].checked,
        "overflow keeps the two toggles checked and opens a single menu of sync directions");
    Check(!app::IsCommandEnabled(app::CmdDirectorySync, context) &&
        !app::IsCommandEnabled(app::CmdLinkedBrowsing, context),
        "directory synchronization and linked browsing are disabled in a single pane");
    for (const auto language : {L"zh-CN", L"en-US"}) {
        l10n::SetLanguage(language);
        const bool english = std::wstring_view(language) == L"en-US";
        const auto wide = ui::MakeToolbarLayout(1500, 1, 44, 4, 80, 224);
        const auto compact = ui::MakeToolbarLayout(420, 1, 44, 4, 80, 64);
        const auto standard = ui::MakeToolbarLayout(1000, 1, 44, 4, 80, 224);
        Check(standard.placed_commands.size() >= 2 &&
            standard.placed_commands[1].command == app::CmdDetailsPanel &&
            std::ranges::find(standard.placed_commands, app::CmdTerminalPanel,
                &ui::ToolbarCommandPlacement::command) == standard.placed_commands.end(),
            "details is visible on the default toolbar and terminal belongs to the picker switches");
        const auto menu = app::BuildToolbarOverflowMenu(ui::kDefaultToolbarOrder, wide, context, 0);
        Check(!wide.has_overflow && menu.size() == 1 && menu.front().command == app::CmdCustomizeCommands,
            "wide toolbar offers customization without an all-command menu");
        Check(menu.front().text == (english ? L"Customize toolbar…" : L"自定义工具栏…"),
            "customization entry is localized and names the toolbar");
        Check(!Has(menu, app::CmdDetailsPanel) && !Has(menu, app::CmdAdvancedSearch) &&
            !Has(menu, app::CmdViewBase) && !Has(menu, app::CmdInstallFullIndex),
            "unpinned view and application settings stay out of toolbar overflow");
        const auto overflow = app::BuildToolbarOverflowMenu(ui::kDefaultToolbarOrder, compact, context, 2);
        Check(compact.has_overflow && overflow.size() > 1 &&
            overflow.size() == ui::kDefaultToolbarOrder.size() - compact.placed_commands.size() + 1,
            "compact toolbar exposes exactly folded buttons plus customization");
        std::vector<int> expected;
        for (const int id : ui::kDefaultToolbarOrder)
            if (std::none_of(compact.placed_commands.begin(), compact.placed_commands.end(),
                [=](const auto& placed) { return placed.command == id; })) expected.push_back(id);
        bool same_order = true;
        for (size_t i = 0; i < expected.size(); ++i) same_order &= overflow[i].command == expected[i];
        Check(same_order, "overflow preserves configured toolbar order");
        const auto split = std::find_if(overflow.begin(), overflow.end(),
            [](const auto& item) { return item.command == app::CmdSplitMenu; });
        Check(split != overflow.end() && split->children.size() == 5 &&
            std::any_of(split->children.begin(), split->children.end(), [](const auto& item) { return item.radio; }),
            "split layouts form one checked submenu rather than five root entries");
        const std::array<int, 5> synthetic{app::CmdCopy, app::CmdCopy, app::CmdNewMenu,
            app::CmdCustomizeCommands, 5999};
        const auto empty_layout = ui::ToolbarLayout{};
        const auto clean = app::BuildToolbarOverflowMenu(synthetic, empty_layout, context, 0);
        Check(clean.size() == 3 && clean[0].command == app::CmdCopy &&
            clean[1].command == app::CmdNewMenu && !clean[1].children.empty() && !clean[0].enabled,
            "overflow deduplicates commands, retains disabled state and groups New");
        Check(app::BuildToolbarContextMenu(false).size() == 1 &&
            app::BuildToolbarContextMenu(true).size() == 2,
            "toolbar background and button context menus contain one or two actions");
        const auto empty_toolbar = ui::MakeToolbarLayout(760, 1, 44, 4, 80, 64, 0, false, false, std::span<const int>{});
        Check(!empty_toolbar.has_overflow && empty_toolbar.placed_commands.empty() &&
            app::BuildToolbarOverflowMenu({}, empty_toolbar, context, 0).size() == 1,
            "an empty toolbar retains a customization entry so buttons can be restored");
        const auto view = app::BuildViewMenu(ui::ViewMode::Details, false, false);
        const auto grid = app::BuildViewMenu(ui::ViewMode::LargeIcons, false, true);
        Check(view.size() == 4 && view[0].choices.size() == 6 && !view[1].enabled &&
            view[0].choices[5].text == (english ? L"Photos" : L"照片") &&
            view[0].choices[5].command == app::CmdPhotoViewBase + 2 &&
            view[0].choices[3].text == (english ? L"Grid" : L"网格") &&
            view[0].choices[3].command == app::CmdViewBase + 2 &&
            view[0].selected_choice == 0 &&
            view[0].choices[0].command == app::CmdViewBase + 5 &&
            ui::command_icons::FromGlyph(view[0].choices[0].glyph) == ui::command_icons::Icon::List &&
            view[0].choices[1].command == app::CmdViewBase + 4 &&
            ui::command_icons::FromGlyph(view[0].choices[1].glyph) == ui::command_icons::Icon::Details &&
            view[2].command == app::CmdFlatView && !Has(view, app::CmdDetailsPanel) &&
            view[3].command == app::CmdTerminalPanel && view[3].toggle && view[3].shortcut.empty(),
            "view picker uses icon-and-lines for details and two columns of lines for list");
        Check(grid.size() == 4 && grid[0].selected_choice == 3 && grid[1].choice_slider &&
            grid[1].choices.size() == 4 && grid[1].choices[0].command == app::CmdViewBase + 3 &&
            grid[1].selected_choice == 2 && grid[1].choices[3].command == app::CmdViewBase &&
            grid[0].choices[3].glyph != grid[0].choices[2].glyph &&
            grid[0].choices[2].glyph != grid[0].choices[4].glyph && grid.back().checked,
            "selected grid adds a four-step slider before the switches");
        Check(std::ranges::all_of(grid[1].choices, [](const auto& choice) {
            return choice.icon_resource != choice.selected_icon_resource &&
                FindResourceW(nullptr, MAKEINTRESOURCEW(choice.icon_resource), RT_RCDATA) &&
                FindResourceW(nullptr, MAKEINTRESOURCEW(choice.selected_icon_resource), RT_RCDATA);
        }), "each slider step has embedded Files outline and filled artwork");
        ui::FluentMenuModel view_model;
        view_model.SetItems(view);
        view_model.Layout(nullptr, 1.0f);
        const float collapsed_switch_top = view_model.RowTopPx(2);
        const int collapsed_height = view_model.HeightPx();
        Check(view_model.RowHeightPx(1) == 0 && view_model.NextEnabled(0, 1) == 2,
            "collapsed size control reserves no space and is skipped by the keyboard");
        Check(!view_model.PatchCommands(grid) && view_model.ReplaceLiveItems(grid) &&
            view_model.At(0)->selected_choice == 3 && view_model.At(1)->choice_slider,
            "open view picker can reveal the sizes and change the highlight in place");
        view_model.Layout(nullptr, 1.0f);
        const int expanded_height = view_model.HeightPx();
        view_model.SetSliderReveal(0.5f);
        Check(view_model.HeightPx() > collapsed_height && view_model.HeightPx() < expanded_height &&
            view_model.RowTopPx(2) == collapsed_switch_top + view_model.RowHeightPx(1) &&
            view_model.HitTestRow(view_model.RowTopPx(2) + 2) == 2,
            "partially revealed slider moves the switches and their hit targets together");
        Check(app::FindCommandDescriptor(app::CmdAdvancedSearch) && app::FindCommandDescriptor(app::CmdApplications),
            "advanced and namespace actions remain available in the command catalog");
    }
    l10n::SetLanguage(L"zh-CN");
    if (argc == 2 && std::string_view(argv[1]) == "--menus-only") {
        OleUninitialize();
        std::printf("%d passed, %d failed\n", passed, failed);
        return failed ? 1 : 0;
    }
    {
        auto owned = std::make_unique<AppState>();
        auto& s = *owned;
        s.isolatedTest = true;
        s.accentColor = ui::HexColor(0x0078D4);
        s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = false;
        s.appPrefs.auto_folder_size = false;
        s.window_tabs.EnsureDefault(); s.pane = s.window_tabs.Active()->FocusedPane();
        s.pane->header_animation.opacity = 1.0f;
        auto* tab = s.pane->ActiveTab();
        tab->current_path = root.wstring(); tab->loading = false;
        tab->SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
        s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Pulse toolbar menu fixture", WS_POPUP,
            -30000, -30000, 1500, 760, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        Check(s.hwnd && s.compositor.Init(s.hwnd), "initialize isolated production toolbar renderer");
        if (s.compositor.Dc()) {
            s.compositor.RecreateTextFormats(1.0f);
            s.renderer.SetCompositor(&s.compositor);
            ui::FluentMenu menu;
            Check(menu.Create(s.hwnd, &s.compositor, 1), "initialize normal Fluent menu snapshots");
            for (const bool dark : {false, true}) {
                menu.SetTheme(dark, ui::HexColor(0x0078D4));
                const auto name = dark ? L"dark" : L"light";
                Check(menu.SaveDebugSnapshot((root / (std::wstring(L"toolbar-context-") + name + L".png")).c_str(),
                    app::BuildToolbarContextMenu(true)), "save two-action toolbar context menu");
                const auto layout = ui::MakeToolbarLayout(420, 1, 44, 4, 80, 64);
                Check(menu.SaveDebugSnapshot((root / (std::wstring(L"toolbar-overflow-") + name + L".png")).c_str(),
                    app::BuildToolbarOverflowMenu(ui::kDefaultToolbarOrder, layout, context, 0)),
                    "save compact toolbar overflow menu");
                const auto view = app::BuildViewMenu(dark ? ui::ViewMode::MediumIcons : ui::ViewMode::Details, false, dark);
                Check(menu.SaveDebugSnapshot((root / (std::wstring(L"view-layout-") + name + L".png")).c_str(), view),
                    "save layout picker with a highlighted icon");
                if (!dark) Check(menu.SaveDebugSnapshot((root / L"view-grid-light.png").c_str(),
                    app::BuildViewMenu(ui::ViewMode::LargeIcons, false, false)),
                    "save the Files size icons in the light theme");
            }
            tab->view_mode = ui::ViewMode::Details;
            for (const auto key : {VK_RIGHT, VK_RIGHT, VK_RIGHT, VK_RETURN, VK_DOWN, VK_RIGHT, VK_ESCAPE})
                PostMessageW(s.hwnd, WM_KEYDOWN, key, 0);
            ShowViewDropdown(s, 0);
            Check(tab->EffectiveViewMode() == ui::ViewMode::LargeIcons,
                "keyboard selects grid and then large icons in one production popup");
            tab->view_mode = ui::ViewMode::Details;
            for (const auto key : {VK_RIGHT, VK_RETURN, VK_RIGHT, VK_RETURN, VK_RIGHT, VK_RETURN,
                    VK_RIGHT, VK_RETURN, VK_RIGHT, VK_RETURN, VK_LEFT, VK_LEFT, VK_LEFT, VK_LEFT, VK_LEFT, VK_RETURN,
                    VK_RIGHT, VK_RETURN, VK_ESCAPE})
                PostMessageW(s.hwnd, WM_KEYDOWN, key, 0);
            ShowViewDropdown(s, 0);
            Check(tab->EffectiveViewMode() == ui::ViewMode::List,
                "all six layout buttons keep the production popup open for another choice");
            tab->view_mode = ui::ViewMode::Details;
            s.scale = 1.0f;
            const auto panels_vm = BuildVm(s, false);
            const auto panels = ui::MakeToolbarLayout(1500, 1, s.renderer.TitleBarHeight(), s.renderer.Margin(),
                s.renderer.NewButtonWidthPx(false), s.renderer.EffectiveSidebarWidth(1500),
                0, false, false, panels_vm.toolbar_order);
            constexpr D2D1_RECT_F bounds{0, 0, 1500, 760};
            const auto hit_panel = [&](int command) {
                const auto placed = std::ranges::find(panels.placed_commands, command, &ui::ToolbarCommandPlacement::command);
                if (placed == panels.placed_commands.end()) return ui::HitTestResult{};
                const auto& rc = placed->bounds;
                return s.renderer.HitTest(panels_vm, bounds, (rc.left + rc.right) * 0.5f, (rc.top + rc.bottom) * 0.5f);
            };
            const auto details = hit_panel(app::CmdDetailsPanel);
            Check(details.region == ui::HitTestResult::DetailsToggle,
                "production toolbar hit region routes to the details command");
            const auto terminal_tooltip = [&] {
                ui::FluentMenuModel model;
                model.SetItems(app::BuildViewMenu(ui::ViewMode::Details, false, false));
                return model.TooltipText(model.Count() - 1);
            };
            Check(terminal_tooltip() == l10n::Get(l10n::StringId::TerminalPanel) + L"  Ctrl+Shift+F4",
                "terminal switch hover contains its complete default shortcut");
            const app::CommandShortcutOverride rebound{app::CmdTerminalPanel, {'Y', true, true}};
            app::ConfigureCommandShortcuts(std::span{&rebound, 1});
            Check(terminal_tooltip() == l10n::Get(l10n::StringId::TerminalPanel) + L"  Ctrl+Shift+Y",
                "terminal switch hover uses the customized shortcut");
            app::ConfigureCommandShortcuts({});
            DispatchMenuCommand(s, app::CmdDetailsPanel);
            Check(s.showDetailsPanel && BuildCommandContext(s).details_panel_open,
                "details command opens and selects the toolbar panel");
            const auto toggle_terminal = [&] {
                for (const auto key : {VK_DOWN, VK_DOWN, VK_RETURN, VK_ESCAPE})
                    PostMessageW(s.hwnd, WM_KEYDOWN, key, 0);
                ShowViewDropdown(s, 0);
            };
            toggle_terminal();
            const auto open_context = BuildCommandContext(s);
            Check(open_context.terminal_panel_open && !open_context.details_panel_open &&
                app::BuildCommandMenuItem(app::CmdTerminalPanel, open_context).checked,
                "terminal opens from the picker switch and takes over panel selection");
            toggle_terminal();
            Check(!s.showTerminalPanel && BuildCommandContext(s).details_panel_open,
                "closing the terminal restores the selected details panel");
            StopEmbeddedTerminal(*s.window_tabs.Active());
            DispatchMenuCommand(s, app::CmdDetailsPanel);
            for (const auto& sample : {std::tuple{false, 1.0f, 1500}, std::tuple{true, 1.5f, 760},
                                      std::tuple{true, 2.0f, 540}, std::tuple{true, 1.0f, 1500}}) {
                const auto [dark, scale, dip_width] = sample;
                s.appPrefs.toolbar_order.assign(ui::kDefaultToolbarOrder.begin(), ui::kDefaultToolbarOrder.end());
                if (dark && dip_width == 1500) s.appPrefs.toolbar_order = {app::CmdSplitMenu,
                    app::CmdLayoutSingle, app::CmdLayoutTwoVertical, app::CmdLayoutTwoHorizontal,
                    app::CmdLayoutThree, app::CmdLayoutFourGrid, app::CmdCopy};
                s.scale = scale; s.darkMode = dark;
                const int width = static_cast<int>(dip_width * scale), height = static_cast<int>(660 * scale);
                SetWindowPos(s.hwnd, nullptr, -30000, -30000, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
                s.compositor.Resize(width, height); s.compositor.RecreateTextFormats(scale); s.renderer.SetScale(scale);
                if (scale > 1.0f) {
                    menu.SetScale(scale);
                    menu.SetTheme(dark, s.accentColor);
                    const auto filename = L"view-grid-" + std::to_wstring(static_cast<int>(scale * 100)) + L".png";
                    Check(menu.SaveDebugSnapshot((root / filename).c_str(),
                        app::BuildViewMenu(ui::ViewMode::MediumIcons, false, true)),
                        "render the layout row, slider and switches at high DPI");
                }
                auto vm = BuildVm(s, false); vm.safe_mode = true;
                const float left = s.renderer.EffectiveSidebarWidth(static_cast<float>(width));
                const auto layout = ui::MakeToolbarLayout(static_cast<float>(width), scale, s.renderer.TitleBarHeight(),
                    s.renderer.Margin(), s.renderer.NewButtonWidthPx(width-left < 600*scale), left,
                    vm.pane.filter_expand, false, false, vm.toolbar_order);
                if (dark && dip_width == 1500) {
                    const auto anchor = s.renderer.SplitCommandRect(static_cast<float>(width));
                    Check(anchor.left == layout.commands[6].left && anchor.right == layout.commands[6].right &&
                        layout.placed_commands.front().command == app::CmdSplitMenu,
                        "split dropdown anchor follows a reordered toolbar button");
                }
                const auto hit = s.renderer.HitTest(vm, D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height)),
                    (layout.overflow.left + layout.overflow.right) / 2, (layout.overflow.top + layout.overflow.bottom) / 2);
                Check(hit.region == ui::HitTestResult::ToolbarMore && hit.label == l10n::Get(layout.has_overflow
                    ? l10n::StringId::More : l10n::StringId::CustomizeCommands),
                    "toolbar action and tooltip follow the actual overflow layout");
                const auto pane_bounds = vm.pane_slots.empty() ? s.renderer.ContentRect(static_cast<float>(width),
                    static_cast<float>(height)) : vm.pane_slots.front().rect;
                const auto view_button = s.renderer.PaneViewButtonRect(pane_bounds, vm.pane.filter_expand);
                const auto view_hit = s.renderer.HitTest(vm, D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height)),
                    (view_button.left + view_button.right) / 2, (view_button.top + view_button.bottom) / 2);
                Check(view_hit.region == ui::HitTestResult::PaneViewButton,
                    "settled pane view picker remains visible and clickable beside direct view buttons");
                auto* dc = s.compositor.Dc(); dc->BeginDraw(); dc->Clear(D2D1::ColorF(0, 0));
                s.renderer.Render(vm, D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height)),
                    ui::MakeTheme(dark, ui::HexColor(0x0078D4)));
                Check(SUCCEEDED(dc->EndDraw()), "render separate toolbar customize and pane view icons");
                const auto name = std::wstring(dark ? L"toolbar-dark-" : L"toolbar-light-") +
                    std::to_wstring(static_cast<int>(scale * 100)) + L"-" + std::to_wstring(dip_width) + L".png";
                Check(s.compositor.SaveSnapshot((root / name).c_str()), "save production toolbar and view header frame");
            }
            s.appPrefs.toolbar_order.assign(ui::kDefaultToolbarOrder.begin(), ui::kDefaultToolbarOrder.end());
            const auto original_order = s.appPrefs.toolbar_order;
            const auto original_shortcuts = s.appPrefs.command_shortcuts;
            customization_snapshot = (root / L"toolbar-customize-production.png").wstring();
            const auto timer = SetTimer(nullptr, 0, 80, CaptureCustomization);
            if (timer) ShowCommandCustomization(s);
            if (timer) KillTimer(nullptr, timer);
            Check(customization_captured, "capture the real application customization entry with production command icons");
            Check(s.appPrefs.toolbar_order == original_order && std::equal(s.appPrefs.command_shortcuts.begin(),
                s.appPrefs.command_shortcuts.end(), original_shortcuts.begin(), original_shortcuts.end(),
                [](const auto& left, const auto& right) { return left.command == right.command && left.shortcut == right.shortcut; }),
                "cancelling the application customization entry preserves toolbar and shortcut preferences");
            s.renderer.SetCompositor(nullptr); s.compositor.Shutdown();
        }
        if (s.hwnd) DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
    }
    if (!(argc == 2 && std::string_view(argv[1]) == "--toolbar-only")) {
        bench::RunToolbarCustomizationChecks(root, Check);
        bench::RunShortcutSettingsChecks(root, Check);
    }
    OleUninitialize();
    std::printf("%d passed, %d failed\n", passed, failed);
    return failed ? 1 : 0;
}
