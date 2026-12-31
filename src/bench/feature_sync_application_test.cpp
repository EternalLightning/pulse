// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/app_internal.h"
#include "../app/app_pane_tools.h"
#include "../app/command_catalog.h"
#include "../fs/pane_comparison.h"
#include "../ui/pane_comparison_badge.h"
#include "../app/app_input.h"
#include "../app/archive_navigation.h"
#include "../app/tab_drag.h"
#include "../app/app_visual_animation.h"
#include "../app/tab_transfer.h"
#include "../app/app_network_locations.h"
#include "../app/network_locations.h"
#include "../app/cloud_roots.h"
#include "../app/cloud_commands.h"
#include "../app/context_menu.h"
#include "../common/user_storage.h"
#include "../ui/ui_renderer_internal.h"
#include "../ui/cloud_status.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "snapshot_output.h"
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>

#include "settings_categories_cases.h"
#include "settings_page_cases.h"
#include "settings_input_cases.h"
#include "cloud_columns_cases.h"
#include "cloud_sidebar_cases.h"
#include "native_material_layer_cases.h"

namespace pulse::ui {
struct FluentMenuTestPeer {
    static bool ChooseByLabel(HWND window, l10n::StringId label, int command = 0) {
        auto* menu = reinterpret_cast<FluentMenu*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (!menu || !menu->open_ || menu->animating_out_) return false;
        if (command == DROPEFFECT_COPY && bench::StreamSnapshots()) {
            const auto& surface = menu->surf_;
            if (surface.bits) bench::EmitSnapshot(L"right-drop.png", surface.w, surface.h, surface.w * 4,
                static_cast<BYTE*>(surface.bits));
        }
        for (int index = 0; index < menu->model_.Count(); ++index) {
            const auto* item = menu->model_.At(index);
            if (item && item->enabled && (command ? item->command == command : item->text == l10n::Get(label))) {
                if (command == app::CmdExtract) menu->BeginDismiss(); // Inspect without extracting.
                else menu->InvokeCommand(item->command);
                return true;
            }
        }
        std::puts("[DIAG] requested command is missing from the opened menu");
        menu->BeginDismiss();
        return false;
    }
};
}

namespace {
pulse::l10n::StringId menu_label;
bool menu_invoked;
int drop_command;

void CALLBACK SelectMenuCommand(HWND, UINT, UINT_PTR timer, DWORD) {
    EnumThreadWindows(GetCurrentThreadId(), [](HWND window, LPARAM context) -> BOOL {
        wchar_t name[64]{};
        GetClassNameW(window, name, ARRAYSIZE(name));
        if (wcscmp(name, L"PulseFluentMenu") != 0 || !IsWindowVisible(window)) return TRUE;
        menu_invoked = pulse::ui::FluentMenuTestPeer::ChooseByLabel(window, menu_label, drop_command);
        KillTimer(nullptr, static_cast<UINT_PTR>(context));
        return FALSE;
    }, static_cast<LPARAM>(timer));
}

int CheckNetworkSidebar(pulse::AppState& s) {
    using namespace pulse;
    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << std::endl;
        failures += !ok;
    };
    const auto root = std::filesystem::absolute(L"bench_data/network-sidebar-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const auto hood = root / L"NetHood";
    std::filesystem::create_directories(hood);
    storage::OverrideDefaultRootForTesting(root.wstring());
    SetEnvironmentVariableW(L"PULSE_TEST_NETWORK_LOCATIONS", hood.c_str());
    const auto shortcut = hood / L"Imported.url";
    const auto another = hood / L"Second.url";
    for (const auto& file : {shortcut, another})
        std::ofstream(file) << "[InternetShortcut]\nURL=https://fixture.invalid/\n";

    s.places.persist = true;
    auto* tab = ActiveTab(s);
    tab->current_path = kNetworkLocationsPath;
    RequestNetworkLocations(s);
    for (int attempt = 0; attempt < 100 && s.sidebar.system_networks.size() < 2; ++attempt) {
        MsgWaitForMultipleObjectsEx(0, nullptr, 20, 0, 0);
        PumpNetworkLocations(s);
    }
    check(s.sidebar.system_networks.size() == 2, "isolated Windows network shortcuts load into the sidebar");

    const auto bounds = D2D1::RectF(0, 0, 640, 680);
    SetWindowPos(s.hwnd, nullptr, 0, 0, 640, 680, SWP_NOZORDER | SWP_NOACTIVATE);
    s.compositor.Resize(640, 680);
    const auto slot_for = [&](const std::wstring& path) -> std::optional<D2D1_RECT_F> {
        const auto vm = BuildVm(s, false);
        std::vector<ui::SidebarSlot> slots;
        ui::LayoutSidebar(vm, s.renderer.SidebarRect(bounds.right, bounds.bottom), s.scale, slots);
        for (const auto& slot : slots) {
            if (slot.group < 0) continue;
            const auto& group = vm.sidebar[static_cast<size_t>(slot.group)];
            if (group.id != static_cast<int>(app::SidebarSectionId::Networks)) continue;
            if (path.empty() ? (slot.kind == ui::SidebarSlot::Header || slot.kind == ui::SidebarSlot::Rail)
                : slot.item >= 0 &&
                app::SameNetworkLocation(group.items[static_cast<size_t>(slot.item)].path, path)) return slot.rc;
        }
        return {};
    };
    const auto choose = [&](const std::wstring& path, l10n::StringId command) {
        const auto slot = slot_for(path);
        if (!slot) {
            std::puts("[DIAG] requested network sidebar row is outside the fixture layout");
            return false;
        }
        const int x = static_cast<int>(slot->left + 24);
        const int y = static_cast<int>((slot->top + slot->bottom) / 2);
        const auto hit = s.renderer.HitTest(BuildVm(s, false), bounds, static_cast<float>(x), static_cast<float>(y));
        const bool hit_expected = hit.sidebar_section == static_cast<int>(app::SidebarSectionId::Networks) &&
            (path.empty() ? hit.region == ui::HitTestResult::SidebarHeader
                : hit.region == ui::HitTestResult::SidebarItem && app::SameNetworkLocation(hit.path, path));
        if (!hit_expected) {
            std::printf("[DIAG] sidebar point (%d,%d) hit region %d, section %d\n",
                x, y, static_cast<int>(hit.region), hit.sidebar_section);
            return false;
        }
        menu_label = command;
        menu_invoked = false;
        const auto timer = SetTimer(nullptr, 0, 200, SelectMenuCommand);
        if (!timer) return false;
        HandleRButtonUp(&s, s.hwnd, WM_RBUTTONUP, 0, MAKELPARAM(x, y));
        KillTimer(nullptr, timer);
        if (!menu_invoked) std::puts("[DIAG] right-click returned before the popup accepted test input");
        return menu_invoked;
    };
    check(choose(shortcut.wstring(), l10n::StringId::SidebarHideNetworkLocation) &&
        !slot_for(shortcut.wstring()) && slot_for(another.wstring()),
        "right-click hides only the selected Windows location from the sidebar");
    check(std::filesystem::exists(shortcut) && tab->EntryCount() == 3,
        "the Windows shortcut and Browse devices entry remain available");
    app::PlacesCatalog reloaded;
    check(s.places.FlushPendingSave(true) && reloaded.Load() &&
        reloaded.HiddenSidebarNetworks() == std::vector{shortcut.wstring()}, "hidden location survives a catalog reload");
    const bool restored = choose(L"", l10n::StringId::SidebarRestoreNetworkLocations) &&
        slot_for(shortcut.wstring()) && s.places.HiddenSidebarNetworks().empty();
    if (!restored) {
        std::printf("[DIAG] restore leaves %zu hidden locations, collapsed mask %lu, hidden mask %lu\n",
            s.places.HiddenSidebarNetworks().size(), static_cast<unsigned long>(s.sidebarCollapsedMask),
            static_cast<unsigned long>(s.sidebarHiddenMask));
    }
    check(restored, "network section context menu restores the hidden shortcut");
    s.places.FlushPendingSave(true);

    ui::FluentMenu preview;
    if (!preview.Create(s.hwnd, &s.compositor, s.scale)) return 2;
    for (const auto* language : {L"zh-CN", L"en-US"}) {
        l10n::SetLanguage(language);
        const std::array<std::wstring_view, 3> labels = l10n::effective_language() == l10n::Language::ZhCN
            ? std::array<std::wstring_view, 3>{L"文件夹始终置顶", L"文件夹跟随排序方向", L"文件夹与文件混排"}
            : std::array<std::wstring_view, 3>{L"Folders always first", L"Folders follow sort direction", L"Mix folders and files"};
        app::BackgroundViewOptions options;
        options.folder_sort = 1;
        const auto items = app::BuildSortMenu(options);
        ui::FluentMenuModel menu;
        menu.SetItems(items);
        bool fits = true;
        for (const float scale : {1.0f, 1.5f}) {
            menu.Layout(s.compositor.DwriteFactory(), scale);
            for (size_t i = 0; i < labels.size(); ++i) {
                const int row = menu.Count() - static_cast<int>(labels.size() - i);
                const auto* item = menu.At(row);
                fits &= item && !menu.LabelTruncated(row) && item->radio_group &&
                    (item->radio == (i == 1)) && item->text == labels[i];
            }
        }
        check(fits, "localized folder sort choices fit at 100% and 150% with the selected radio row");
        check(preview.SaveDebugSnapshot((root / (std::wstring(language) + L"-sort-menu.png")).c_str(), items),
            "render the localized production sort submenu");
    }
    CancelNetworkLocations(s);
    return failures ? 1 : 0;
}

bool CheckDropTransfers(pulse::AppState& s, POINT point) {
    using namespace pulse;
    namespace disk = std::filesystem;
    const auto id = L"drop-transfer-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto local = disk::absolute(disk::path(L"bench_data") / id);
    wchar_t other_path[32768]{};
    const auto n = GetEnvironmentVariableW(L"PULSE_TEST_DROP_DEST_ROOT", other_path, ARRAYSIZE(other_path));
    if (n >= ARRAYSIZE(other_path)) return false;
    const disk::path other(other_path);
    if (n && (!other.is_absolute() || other == other.root_path() || !disk::is_directory(other))) return false;
    const auto root = n ? other / id : local;
    if (!disk::create_directories(local)) return false;
    if (n && !disk::create_directory(root)) {
        disk::remove(local);
        return false;
    }
    const auto volume = ui::LocalDropVolume({root.wstring()});
    const auto other_volume = ui::LocalDropVolume({local.wstring()});
    bool ok = !volume.empty() && !other_volume.empty() && (!n || volume != other_volume);
    storage::OverrideDefaultRootForTesting(local.wstring());
    ok &= s.worker.Start([](app::WorkResult) {});
    s.shortcut_drop_mailbox = std::make_shared<WindowResultMailbox<app::ShortcutDropResult>>(s.hwnd, WM_DROP_SHORTCUTS_RESULT);
    s.ops.SetUiWindow(s.hwnd);
    s.ops.Start([] {});
    ui::DropTargetCallbacks cb;
    cb.drag_over = [&](const auto& paths, POINT pt, DWORD keys, DWORD mask, DWORD pref) {
        return ResolveDropTarget(s, paths, pt, keys, mask, pref);
    };
    cb.drop = [&](const auto& paths, POINT pt, DWORD keys, DWORD mask, DWORD pref) {
        return DropExecute(s, paths, pt, keys, mask, pref);
    };
    s.dropTarget = new ui::WindowDropTarget(s.hwnd, std::move(cb));
    ClientToScreen(s.hwnd, &point);
    POINTL screen{point.x, point.y};
    app::Tab* drop_tab = nullptr;
    const auto transfer = [&](const wchar_t* name, const disk::path& target, const disk::path& source,
                              bool reverse, DWORD keys, DWORD expected) {
        const auto dest = target / name;
        disk::create_directory(dest);
        (drop_tab ? drop_tab : ActiveTab(s))->current_path = fs::NormalizePath(dest.wstring());
        const auto first = source / L"first.txt";
        const auto second = local / L"second.txt";
        std::ofstream(first) << "first";
        std::ofstream(second) << "second";
        std::vector<std::wstring> paths{first.wstring(), second.wstring()};
        if (reverse) std::swap(paths[0], paths[1]);
        auto* data = ui::FileDataObject::Create(paths);
        const bool right = (keys & MK_RBUTTON) != 0;
        const DWORD both = DROPEFFECT_COPY | DROPEFFECT_MOVE | (right ? DROPEFFECT_LINK : 0);
        DWORD effect = both;
        s.dropTarget->DragEnter(data, keys, screen, &effect);
        const auto until = GetTickCount64() + (expected == DROPEFFECT_MOVE ? 5000 : 250);
        while (!right && GetTickCount64() < until && effect == DROPEFFECT_COPY) {
            MSG msg{};
            while (PeekMessageW(&msg, s.hwnd, WM_HEADER_DROP_RESULT, WM_HEADER_DROP_RESULT, PM_REMOVE))
                HandleHeaderDropResult(s);
            effect = both;
            s.dropTarget->DragOver(keys, screen, &effect);
            if (effect == DROPEFFECT_COPY) MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_POSTMESSAGE);
        }
        const auto label = expected == DROPEFFECT_COPY ? l10n::StringId::DropCopy : l10n::StringId::DropMove;
        UINT_PTR timer = 0;
        if (right) {
            effect = both;
            s.dropTarget->DragOver(0, screen, &effect);
            menu_invoked = false;
            menu_label = l10n::StringId::Cancel;
            drop_command = static_cast<int>(expected);
            timer = SetTimer(nullptr, 0, bench::StreamSnapshots() ? 200 : 20, SelectMenuCommand);
        }
        const bool hover = right ? effect && s.dropBadge.starts_with(L"选择操作") :
            effect == expected && s.dropBadge.starts_with(l10n::Get(label));
        const auto before = s.ops.Status().completed_ops;
        effect = both;
        s.dropTarget->Drop(data, right ? 0 : keys, screen, &effect);
        if (timer) KillTimer(nullptr, timer);
        drop_command = 0;
        const bool submitted = effect == expected && data->PerformedEffect() == expected &&
            (!drop_tab || (ActiveTab(s) != drop_tab && !s.dragHoverTab.due));
        data->Release();
        const auto deadline = GetTickCount64() + 10000;
        if (right && (!menu_invoked || !submitted || !hover)) {
            std::printf("[FAIL] %ls menu=%d hover=%d effect=%lu\n", name, menu_invoked, hover, effect);
            return false;
        }
        if (expected == DROPEFFECT_NONE) {
            const bool cancelled = disk::is_empty(dest) && disk::exists(first) && disk::exists(second) &&
                s.ops.Status().completed_ops == before;
            std::printf("[%s] right-cancel\n", cancelled ? "PASS" : "FAIL");
            return cancelled;
        }
        if (expected == DROPEFFECT_LINK) {
            MSG msg{};
            while (GetTickCount64() < deadline) {
                if (PeekMessageW(&msg, s.hwnd, WM_DROP_SHORTCUTS_RESULT, WM_DROP_SHORTCUTS_RESULT, PM_REMOVE)) {
                    int links = 0;
                    for (const auto& file : disk::directory_iterator(dest))
                        if (file.path().extension() == L".lnk") ++links;
                    const bool linked = links == 2 && disk::exists(first) && disk::exists(second);
                    std::printf("[%s] right-link\n", linked ? "PASS" : "FAIL");
                    return linked;
                }
                MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_POSTMESSAGE);
            }
            return false;
        }
        while (effect && GetTickCount64() < deadline && s.ops.Status().completed_ops == before)
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_POSTMESSAGE);
        const auto status = s.ops.Status();
        const bool copy = expected == DROPEFFECT_COPY;
        std::string a, b;
        std::ifstream(dest / first.filename()) >> a;
        std::ifstream(dest / second.filename()) >> b;
        const bool result = hover && submitted && status.completed_ops > before && status.phase == ops::OpPhase::Completed &&
            disk::exists(first) == copy && disk::exists(second) == copy && a == "first" && b == "second";
        std::printf("[%s] %ls hover=%d performed=%lu phase=%d\n", result ? "PASS" : "FAIL", name,
            hover ? 1 : 0, effect, static_cast<int>(status.phase));
        return result;
    };
    // The optional second drive may be under TEMP, where external drags
    // intentionally preserve transient source files even on the same drive.
    if (ok) ok &= transfer(L"same-volume", local, local, false, 0, DROPEFFECT_MOVE);
    if (ok) ok &= transfer(L"ctrl-copy", local, local, false, MK_CONTROL, DROPEFFECT_COPY);
    if (ok) ok &= transfer(L"right-copy", local, local, false, MK_RBUTTON, DROPEFFECT_COPY);
    if (ok) ok &= transfer(L"right-move", local, local, false, MK_RBUTTON, DROPEFFECT_MOVE);
    if (ok) ok &= transfer(L"right-cancel", local, local, false, MK_RBUTTON, DROPEFFECT_NONE);
    if (ok) ok &= transfer(L"right-link", local, local, false, MK_RBUTTON, DROPEFFECT_LINK);
    if (ok && n) {
        ok &= transfer(L"cross-volume", root, local, false, 0, DROPEFFECT_COPY);
        ok &= transfer(L"mixed", root, root, false, 0, DROPEFFECT_COPY);
        ok &= transfer(L"reversed", root, root, true, 0, DROPEFFECT_COPY);
    } else if (!n) {
        std::puts("[SKIP] set PULSE_TEST_DROP_DEST_ROOT to a fixture directory on a second volume for mixed transfers");
    }
    if (ok) {
        const auto original = s.window_tabs.active;
        drop_tab = s.window_tabs.NewTab(local.wstring()).ActiveFolder();
        s.window_tabs.SwitchTab(original);
        BindCurrentLayout(s);
        D2D1_RECT_F bounds{};
        ok = s.renderer.TabItemRect(BuildVm(s, false), static_cast<float>(s.compositor.Width()),
            static_cast<int>(s.window_tabs.items.size() - 1), &bounds);
        POINT center{static_cast<LONG>((bounds.left + bounds.right) / 2),
            static_cast<LONG>((bounds.top + bounds.bottom) / 2)};
        ClientToScreen(s.hwnd, &center);
        screen = {center.x, center.y};
        if (ok) ok &= transfer(L"tab-same-volume", local, local, false, 0, DROPEFFECT_MOVE);
        if (ok) ok &= transfer(L"tab-ctrl-copy", local, local, false, MK_CONTROL, DROPEFFECT_COPY);
        if (ok && n) ok &= transfer(L"tab-cross-volume", root, local, false, 0, DROPEFFECT_COPY);
    }
    s.dropTarget->Release();
    s.dropTarget = nullptr;
    s.shortcut_drop_mailbox->Close();
    s.worker.Stop();
    s.ops.Stop();
    disk::remove_all(local);
    if (n) disk::remove_all(root);
    return ok;
}

int CheckTabSplit(pulse::AppState& s) {
    using namespace pulse;
    auto& tabs = s.window_tabs;
    for (int i = 0; i < 3; ++i) tabs.NewTab(app::MakeHomePath());
    const auto drag = [&](int from, int to, bool vertical, bool cancel) {
        s.appPrefs.vertical_tabs = vertical;
        tabs.SwitchTab(from);
        BindCurrentLayout(s);
        auto* source = tabs.Active()->FocusedPane();
        auto* target = tabs.items[to].get();
        auto* original = target->FocusedPane();
        auto count = tabs.items.size();
        auto vm = BuildVm(s, false);
        const float width = static_cast<float>(s.compositor.Width());
        D2D1_RECT_F a{}, b{};
        if (!s.renderer.TabItemRect(vm, width, from, &a) || !s.renderer.TabItemRect(vm, width, to, &b))
            return false;
        const POINT start{static_cast<LONG>((a.left + a.right) / 2), static_cast<LONG>((a.top + a.bottom) / 2)};
        const int x = static_cast<int>((b.left + b.right) / 2);
        const int y = static_cast<int>((b.top + b.bottom) / 2);
        if (cancel) {
            HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(start.x, start.y));
            const bool armed = s.tabDrag.pending && s.tabDrag.source == tabs.items[from].get();
            std::swap(tabs.items[from], tabs.items[to]);
            const bool cancelled = !UpdateTabDrag(s, x, y) && !s.tabDrag.pending && !s.tabDrag.active;
            std::swap(tabs.items[from], tabs.items[to]);
            if (GetCapture() == s.hwnd) ReleaseCapture();
            if (!armed || !cancelled) {
                std::puts("[FAIL] tab replaced between press and drag threshold");
                return false;
            }
        }
        s.tabDrag = {.pending = true, .index = from, .press = start};
        UpdateTabDrag(s, x, y);
        const auto due = s.tabDrag.due;
        if (!due || s.tabDrag.candidate != to || s.tabDrag.drop.kind == TabDropKind::Split) {
            std::printf("[FAIL] center %d -> %d at (%d,%d), candidate %d, kind %d\n",
                from, to, x, y, s.tabDrag.candidate, static_cast<int>(s.tabDrag.drop.kind));
            return false;
        }
        TickTabDrag(s, due - 1);
        if (s.tabDrag.drop.kind == TabDropKind::Split) return false;
        TickTabDrag(s, due);
        UpdateTabDrag(s, x + 2, y - 2);
        const auto preview = BuildVm(s, false);
        if (s.tabDrag.drop.target != target || preview.tab_split_target != to ||
            preview.drag_badge != l10n::Pick(L"左右分栏", L"Split side by side") ||
            preview.pane_slots.size() != 2 || !preview.pane_slots[1].focused ||
            preview.pane_slots[0].rect.right >= preview.pane_slots[1].rect.left ||
            tabs.items.size() != count || target->panes.size() != 1) {
            std::printf("[FAIL] split preview (%d,%d) target=%d slots=%zu\n", x, y, preview.tab_split_target,
                preview.pane_slots.size());
            return false;
        }
        const auto bounds = D2D1::RectF(0, 0, width, static_cast<float>(s.compositor.Height()));
        s.compositor.Dc()->BeginDraw();
        s.renderer.Render(preview, bounds, ui::MakeTheme(false, ui::HexColor(0x0078D4)));
        if (FAILED(s.compositor.Dc()->EndDraw())) return false;
        if (!cancel && bench::StreamSnapshots() &&
            !bench::SaveSnapshot(s.compositor, vertical ? L"vertical-split.png" : L"horizontal-split.png")) return false;
        if (cancel) {
            CancelTabDrag(s);
            return tabs.items.size() == count && s.pane == source && BuildVm(s, false).drag_badge.empty();
        }
        HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(x, y));
        return !s.tabDrag.pending && !s.tabDrag.active && !s.tabDrag.due && tabs.items.size() == count - 1 && tabs.Active() == target && target->panes.size() == 2 &&
            target->panes[0].get() == original && target->panes[1].get() == source && s.pane == source &&
            target->layout == app::LayoutPreset::TwoVertical;
    };
    if (!drag(0, 3, false, true) || !drag(0, 3, false, false) ||
        CanSplitLayoutTabs(s, 0, 2) || !drag(1, 0, false, false)) {
        std::puts("[FAIL] consecutive horizontal merges, cancellation or pane identity");
        return 1;
    }
    for (int i = 0; i < 4; ++i) tabs.NewTab(app::MakeHomePath());
    if (!drag(2, 3, true, false) || !drag(4, 3, true, false)) {
        std::puts("[FAIL] consecutive vertical merges");
        return 1;
    }
    auto* top = &tabs.NewTab(app::MakeHomePath());
    auto* bottom = tabs.NewTab(app::MakeHomePath()).FocusedPane();
    BindCurrentLayout(s);
    if (!SplitLayoutTabs(s, 5, 4, true) || tabs.Active() != top ||
        top->layout != app::LayoutPreset::TwoHorizontal || s.pane != bottom) {
        std::puts("[FAIL] explicit stacked split");
        return 1;
    }
    std::puts("[PASS] both tab orientations, consecutive merges, cancellation, non-adjacent split, pane identity, nested rejection and explicit stacked split");

    s.appPrefs.vertical_tabs = false;
    auto* first = tabs.items.front().get();
    auto* last = tabs.items.back().get();
    tabs.tab_groups.push_back({7, L"Project", 0x4466aa, false});
    tabs.items[2]->tab_group = tabs.items[3]->tab_group = 7;
    const auto begin = [&](int index, bool chip = false) {
        tabs.SwitchTab(index);
        BindCurrentLayout(s);
        s.tabDrag = {.pending = true, .from_chip = chip, .group_id = chip ? 7 : 0,
            .index = index, .press = {0, 0}, .source = tabs.Active()};
    };
    const auto geometry = [&] {
        return s.renderer.ComputeTabStrip(BuildVm(s, false), static_cast<float>(s.compositor.Width()));
    };
    begin(0);
    auto strip = geometry();
    const int y = static_cast<int>(strip.y + strip.h / 2);
    UpdateTabDrag(s, static_cast<int>(strip.Tab(4)->right - 3), y);
    const bool jump = s.tabDrag.drop.index == 5 && tabs.items[0].get() == first;
    float midway = 0;
    if (s.renderer.MotionEnabled()) {
        for (auto& pair : s.tabTracks) pair.second.t0 -= std::chrono::milliseconds(65);
        TickVisualAnimations(s);
        midway = s.tabOffsets.at(last);
        if (midway >= 0 || midway <= -3 * s.scale / strip.pitch) {
            std::puts("[FAIL] insertion did not pass through an intermediate position");
            return 1;
        }
    }
    UpdateTabDrag(s, static_cast<int>(strip.Tab(2)->right - 3), y);
    const bool reverse = s.tabDrag.drop.index == 3 && s.tabDrag.drop.group == 7;
    if (s.renderer.MotionEnabled()) {
        const auto track = s.tabTracks.find(last);
        if (track == s.tabTracks.end() || track->second.start != midway || track->second.end != 0) {
            std::puts("[FAIL] reversing did not start at the visible position");
            return 1;
        }
        for (auto& pair : s.tabTracks) pair.second.t0 -= std::chrono::milliseconds(200);
        TickVisualAnimations(s);
        if (s.tabOffsets.count(last) || !s.tabTracks.empty()) return 1;
        std::puts("[PASS] intermediate slide, continuous reversal and idle convergence");
    }
    CommitTabDrag(s);
    if (!jump || !reverse || tabs.items[2].get() != first || first->tab_group != 7 || tabs.Active() != first) {
        std::puts("[FAIL] fast reversal and exact insertion inside a group");
        return 1;
    }
    tabs.tab_groups.front().collapsed = true;
    begin(4);
    strip = geometry();
    const auto* chip = strip.ChipById(7);
    if (!chip || !UpdateTabDrag(s, static_cast<int>((chip->left + chip->right) / 2), y) ||
        s.tabDrag.drop.kind != TabDropKind::JoinGroup) return 1;
    CommitTabDrag(s);
    if (last->tab_group != 7 || tabs.tab_groups.front().collapsed || tabs.Active() != last) return 1;
    begin(1, true);
    strip = geometry();
    UpdateTabDrag(s, static_cast<int>(strip.Tab(0)->left + 2), y);
    CommitTabDrag(s);
    if (tabs.items[3].get() != last || tabs.items[4]->tab_group != 0 || tabs.items[0]->tab_group != 7) {
        std::puts("[FAIL] group runs move intact");
        return 1;
    }
    std::puts("[PASS] large pointer jump, reversal, insertion, collapsed group and whole-group move");
    return 0;
}

int CheckDeleteSelection(pulse::AppState& s) {
    using namespace pulse;
    namespace disk = std::filesystem;
    const auto root = disk::absolute(disk::path(L"bench_data") / (L"delete-selection-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    if (!disk::create_directories(root)) return 2;
    const auto first = root / L"a.txt", second = root / L"b.txt", saved = root / L"old.txt";
    std::ofstream(first) << "keep";
    std::ofstream(second) << "old";
    auto& tab = *ActiveTab(s);
    tab.current_path = fs::NormalizePath(root.wstring());
    tab.loading = false;
    auto rows = std::make_shared<std::vector<fs::DirEntry>>();
    if (!fs::EnumerateDirectory(tab.current_path, *rows) || rows->size() != 2) return 2;
    tab.SetSnapshot(rows);
    tab.SelectAll();
    disk::rename(second, saved);
    std::ofstream(second) << "new";
    s.ops.SetUiWindow(s.hwnd);
    s.ops.Start([] {});
    DeleteSelected(s, false);
    const auto deadline = GetTickCount64() + 5000;
    while (s.ops.HasPendingFileOperations() && GetTickCount64() < deadline) Sleep(5);
    const auto status = s.ops.Status();
    s.ops.Stop();
    const auto read = [](const disk::path& file) {
        std::string contents;
        std::ifstream(file) >> contents;
        return contents;
    };
    const bool protected_all = status.phase == ops::OpPhase::Failed &&
        status.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) &&
        status.failed_path == fs::NormalizePath(second.wstring()) &&
        read(first) == "keep" && read(saved) == "old" && read(second) == "new";
    std::printf("[%s] a stale selected row prevents the entire delete before any mutation\n",
        protected_all ? "PASS" : "FAIL");
    ops::DeleteConfirmation review;
    review.plan.review_queued_selection = true;
    review.plan.targets.push_back({first.wstring(), {first.wstring()}, ops::DeleteDisposition::RecycleRequested, {}});
    const auto recycling = ui::BuildDeleteConfirmationSpec(review);
    review.plan.review_queued_selection = false;
    review.plan.review_folder_contents = true;
    const auto folder = ui::BuildDeleteConfirmationSpec(review);
    const bool guarded = folder.cancel_is_default && folder.confirm_text == recycling.confirm_text &&
        folder.message != recycling.message && folder.rows.size() == 1;
    std::printf("[%s] undo warns about folder contents and defaults to cancel\n", guarded ? "PASS" : "FAIL");
    review.plan.review_folder_contents = false;
    review.plan.review_queued_selection = true;
    review.plan.targets.front().disposition = ops::DeleteDisposition::Permanent;
    const auto permanent = ui::BuildDeleteConfirmationSpec(review);
    const bool distinct = recycling.cancel_is_default && permanent.cancel_is_default &&
        recycling.confirm_text != permanent.confirm_text && permanent.confirm_text == l10n::Get(l10n::StringId::PermanentDelete) &&
        !recycling.rows.empty() && !permanent.rows.empty() && recycling.message != permanent.message;
    std::printf("[%s] queued review distinguishes recycle and permanent delete, both default to cancel\n",
        distinct ? "PASS" : "FAIL");
    disk::remove_all(root);
    return protected_all && distinct && guarded ? 0 : 1;
}

int CheckFileDrag(pulse::AppState& s) {
    using namespace pulse;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
        failures += !ok;
    };
    auto& tab = *ActiveTab(s);
    tab.current_path = fs::NormalizePath(LR"(C:\PulseDragFixture)");
    tab.loading = false;
    tab.view_mode = ui::ViewMode::Details;
    auto rows = std::make_shared<std::vector<fs::DirEntry>>(2);
    auto& folder = rows->front();
    folder.name = L"Folder";
    folder.is_dir = true;
    folder.attrs = FILE_ATTRIBUTE_DIRECTORY;
    rows->back().name = L"ordinary file name.txt";
    tab.SetSnapshot(rows);
    auto vm = BuildVm(s, false);
    const auto window = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()),
        static_cast<float>(s.compositor.Height()));
    const auto pane = s.renderer.ContentRect(window.right, window.bottom);
    POINT folder_point{}, file_point{}, blank_point{};
    const auto x = static_cast<LONG>(pane.left + 40 * s.scale);
    const auto locate_rows = [&](const ui::WindowViewModel& view) {
        folder_point = file_point = blank_point = {};
        for (LONG y = static_cast<LONG>(pane.top + s.renderer.PaneHeaderHeight()); y < pane.bottom; ++y) {
            const auto hit = s.renderer.HitTest(view, window, static_cast<float>(x), static_cast<float>(y));
            if (hit.region == ui::HitTestResult::Row && hit.index == 0) folder_point = {x, y};
            if (hit.region == ui::HitTestResult::Row && hit.index == 1) file_point = {x, y};
            if (hit.region == ui::HitTestResult::Pane && hit.pane_index >= 0) blank_point = {x, y};
        }
        return folder_point.y && file_point.y && blank_point.y;
    };
    locate_rows(vm);
    check(folder_point.y && file_point.y && blank_point.y, "hit-test finds both items and the pane background");
    if (folder_point.y && file_point.y && blank_point.y) {
        const auto press = [&](POINT point, int expected) {
            HandleRButtonDown(&s, s.hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(point.x, point.y));
            const bool armed = s.marqueePending && s.rightDragRow == expected && tab.IsSelected(0);
            if (GetCapture() == s.hwnd) ReleaseCapture();
            HandleCaptureChanged(&s, s.hwnd, WM_CAPTURECHANGED, 0, 0);
            return armed && !s.marqueePending && s.rightDragRow == -1;
        };
        tab.SelectOnly(0);
        check(press(file_point, 1) && press(blank_point, -1),
            "right press arms file drag only over an item and preserves selection on capture loss");
        HandleRButtonDown(&s, s.hwnd, WM_RBUTTONDOWN, MK_RBUTTON, MAKELPARAM(file_point.x, file_point.y));
        auto replaced = std::make_shared<std::vector<fs::DirEntry>>(*rows);
        replaced->back().name = L"replaced.txt";
        tab.SetSnapshot(replaced);
        HandleMouseMove(&s, s.hwnd, WM_MOUSEMOVE, MK_RBUTTON, MAKELPARAM(file_point.x + 60, file_point.y));
        check(s.rightDragRow == -1 && s.rightDragPath.empty() && s.rightMarqueeCancelled && !tab.IsSelected(1),
            "a refreshed row cannot start a drag for a different file");
        tab.SetSnapshot(rows);
        const std::wstring source_folder = LR"(c:\pulsedragfixture\folder)";
        const std::wstring source_file = LR"(C:\PulseDragFixture\ordinary file name.txt)";
        const DWORD allowed = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        const auto ignored = [&](const std::vector<std::wstring>& sources, POINT point, DWORD keys) {
            return ResolveDropTarget(s, sources, point, keys, allowed) == DROPEFFECT_NONE &&
                s.dropBadge.empty() && s.dropRow == -1 && s.springRow == -1 &&
                DropExecute(s, sources, point, keys, allowed, 0) == DROPEFFECT_NONE;
        };
        check(ignored({source_file}, file_point, MK_RBUTTON) &&
            ResolveDropTarget(s, {source_file}, blank_point, MK_RBUTTON, allowed) == DROPEFFECT_LINK,
            "right drag rejects self and only allows shortcuts in the source folder");
        s.springRow = 0;
        s.springStart = GetTickCount64() - 1000;
        check(ignored({source_file, source_folder}, folder_point, 0) && !s.springEntered,
            "folder within the dragged selection rejects itself before spring navigation");
        check(ignored({source_file}, file_point, 0), "file rejects a drop onto its own row");
        check(ignored({source_folder, source_file}, blank_point, MK_CONTROL),
            "the source directory's blank space rejects an explicit copy");
        check(ResolveDropTarget(s, {source_file}, blank_point, MK_CONTROL | MK_SHIFT, allowed) == DROPEFFECT_LINK &&
            ignored({source_file}, file_point, MK_CONTROL | MK_SHIFT),
            "same-directory links are allowed on empty space but still reject a self drop");
        check(ResolveDropTarget(s, {source_file}, folder_point, 0, allowed) == DROPEFFECT_COPY &&
            ResolveDropTarget(s, {source_file}, folder_point, MK_SHIFT, allowed) == DROPEFFECT_MOVE &&
            s.dropRow == 0 && !s.dropBadge.empty() && s.springRow == 0,
            "another folder still accepts the drag and displays its action");
        check(ignored({source_file}, blank_point, 0),
            "moving back to a redundant target clears the previous folder feedback");
        check(ResolveDropTarget(s, {LR"(C:\PulseOtherFixture\new.txt)"}, blank_point, MK_CONTROL, allowed)
            == DROPEFFECT_COPY, "blank space accepts a file from a different folder");
        ClearDropFeedback(s);

        const auto directory = tab.current_path;
        const auto left_press = [&](bool draggable) {
            const auto file_click = MAKELPARAM(file_point.x, file_point.y);
            tab.ClearSelection();
            HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, file_click);
            const bool ok = tab.IsSelected(1) && s.dragPending == draggable;
            HandleLButtonUp(&s, s.hwnd, WM_LBUTTONUP, 0, file_click);
            tab.SelectOnly(0);
            return ok;
        };
        namespace disk = std::filesystem;
        const auto fixture = disk::absolute(disk::path(L"bench_data") /
            (L"drag-source-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
        if (!disk::create_directories(fixture)) return 2;
        const auto original = fixture / rows->back().name;
        const auto payload = fixture / L"$Rfixture.txt";
        std::ofstream(payload) << "OLD";
        auto recycled = std::make_shared<std::vector<fs::DirEntry>>(*rows);
        recycled->front().full_path = source_folder;
        recycled->back().full_path = original.wstring();
        recycled->back().recycle_path = payload.wstring();
        tab.current_path = L"pulse:recycle";
        tab.SetSnapshot(recycled);
        check(locate_rows(BuildVm(s, false)), "locate recycle rows in their own layout");
        check(ignored({source_file}, folder_point, MK_RBUTTON) &&
            ignored({source_file}, folder_point, MK_LBUTTON) &&
            ResolveVirtualDropTarget(s, folder_point, 0, allowed, 0).empty(),
            "a recycled folder cannot redirect a drop to its former location");
        const auto blocked = [&] {
            tab.SelectOnly(1);
            return SelectedFileDragPaths(tab).empty() && left_press(false) && press(file_point, -1);
        };
        check(disk::exists(payload) && !disk::exists(original) && blocked(),
            "neither mouse button exports a recycled item with a missing original");
        std::ofstream(original) << "NEW";
        check(disk::exists(original) && blocked(),
            "neither mouse button exports a replacement at the recycled item's original path");
        tab.current_path = app::MakeSearchPath(L"fixture");
        tab.SetSnapshot(recycled);
        tab.SelectAll();
        check(SelectedFileDragPaths(tab).empty(), "a mixed selection containing a recycled row rejects the whole drag");
        auto results = std::make_shared<std::vector<fs::DirEntry>>(*recycled);
        results->back().recycle_path.clear();
        results->front().full_path = LR"(pulse:device:abcdef012345\Storage\DCIM)";
        tab.SetSnapshot(results);
        check(locate_rows(BuildVm(s, false)), "locate both results beneath the search header");
        tab.SelectOnly(0);
        check(SelectedFileDragPaths(tab).empty() && press(folder_point, -1),
            "portable device paths never arm an ordinary file drag");
        tab.SelectOnly(1);
        check(SelectedFileDragPaths(tab) == std::vector{original.wstring()} && left_press(true) && press(file_point, 1),
            "a real file in a search result remains draggable with either button");
        disk::remove(original);
        disk::remove(payload);
        disk::remove(fixture);

        tab.current_path = ArchiveViewPath(LR"(C:\PulseDragFixture\test.zip)");
        tab.SetSnapshot(rows);
        tab.ClearSelection();
        check(locate_rows(BuildVm(s, false)), "locate archive rows in their own layout");
        const auto file_click = MAKELPARAM(file_point.x, file_point.y);
        HandleRButtonDown(&s, s.hwnd, WM_RBUTTONDOWN, MK_RBUTTON, file_click);
        const auto end = MAKELPARAM(file_point.x + 60, folder_point.y - 5);
        HandleMouseMove(&s, s.hwnd, WM_MOUSEMOVE, MK_RBUTTON, end);
        check(s.marqueeActive && !s.rightMarqueeCancelled && tab.SelectedCount() == 2,
            "right drag from an archive row selects the intersected entries");
        menu_invoked = false;
        drop_command = app::CmdExtract;
        const auto timer = SetTimer(nullptr, 0, 100, SelectMenuCommand);
        if (!timer) return 2;
        HandleRButtonUp(&s, s.hwnd, WM_RBUTTONUP, 0, end);
        KillTimer(nullptr, timer);
        drop_command = 0;
        check(menu_invoked && !s.marqueeButton && tab.SelectedCount() == 2,
            "releasing the archive marquee offers Extract for the selected entries");
        tab.current_path = directory;
        tab.SetSnapshot(rows);
        tab.ClearSelection();
        locate_rows(vm);
    }

    const auto theme = ui::MakeTheme(false, s.accentColor);
    bool drew_icon = false, drew_name = false;
    const auto bitmap_info = [&](ui::ViewMode mode) {
        vm.pane.view_mode = mode;
        const HBITMAP preview = s.renderer.CreateDragPreview(vm.pane, 1, theme);
        BITMAP bitmap{};
        if (preview) {
            GetObjectW(preview, sizeof(bitmap), &bitmap);
            if (mode == ui::ViewMode::Details && bitmap.bmBits && bitmap.bmWidth > 35 && bitmap.bmHeight == 28) {
                const auto* pixels = static_cast<const uint32_t*>(bitmap.bmBits);
                const auto background = pixels[14 * bitmap.bmWidth + 25];
                for (LONG y = 6; y < 22; ++y) {
                    const auto* line = pixels + y * bitmap.bmWidth;
                    drew_icon |= std::any_of(line + 6, line + 22, [&](auto pixel) { return pixel != background; });
                    drew_name |= std::any_of(line + 28, line + bitmap.bmWidth - 6,
                        [&](auto pixel) { return pixel != background; });
                }
            }
            DeleteObject(preview);
        }
        return bitmap;
    };
    const auto details = bitmap_info(ui::ViewMode::Details);
    const auto list = bitmap_info(ui::ViewMode::List);
    const auto icon = bitmap_info(ui::ViewMode::LargeIcons);
    check(details.bmWidth > 3 * details.bmHeight && details.bmHeight > 0 &&
        list.bmWidth == details.bmWidth && list.bmHeight == details.bmHeight,
        "Details and List produce a compact icon-and-name bitmap");
    check(drew_icon, "Details preview paints the icon with a cold Shell icon cache");
    check(drew_name, "Details preview paints the filename");
    check(icon.bmWidth == icon.bmHeight && icon.bmHeight > details.bmHeight,
        "Large Icons produces a larger square bitmap without a filename column");
    vm.pane.filter_map = std::make_shared<const std::vector<int>>(std::vector<int>{1});
    check(bitmap_info(ui::ViewMode::Details).bmWidth == details.bmWidth && details.bmWidth > 0,
        "filtered results use the selected item's source index for the preview");
    if (blank_point.y) check(CheckDropTransfers(s, blank_point), "OLE feedback, performed effect and disk contents agree");
    return failures ? 1 : 0;
}
}

#include "pane_comparison_cases.h"

int main(int argc, char** argv) {
    if (argc > 1 && std::string_view(argv[1]) == "--native-material-layers-only")
        return RunNativeMaterialLayerCases();
    if (argc > 1 && std::string_view(argv[1]) == "--settings-input-only")
        return RunSettingsInputCases();
    if (argc > 1 && std::string_view(argv[1]) == "--link-migration-only")
        return RunSettingsInputCases(true);
    if (argc > 1 && std::string_view(argv[1]) == "--settings-transfer-only")
        return RunSettingsPageCases(true);
    if (argc > 1 && std::string_view(argv[1]) == "--settings-page-only")
        return RunSettingsPageCases();
    if (argc > 1 && std::string_view(argv[1]) == "--window-effect-preview-only")
        return RunSettingsPageCases(false, true);
    if (argc > 1 && std::string_view(argv[1]) == "--cloud-sidebar-only")
        return RunCloudSidebarCases();
    if (argc > 1 && std::string_view(argv[1]) == "--cloud-columns-only")
        return RunCloudColumnsCases();
    if(argc>1 && std::string_view(argv[1])=="--settings-categories") {
        try { return RunSettingsCategories(); }
        catch(const std::exception& error) { std::cerr<<"[FAIL] settings fixture: "<<error.what()<<std::endl;return 2; }
    }
    using namespace pulse;
    const bool split_only = argc == 2 && std::string_view(argv[1]) == "--tab-split-only";
    const bool file_drag_only = argc == 2 && std::string_view(argv[1]) == "--file-drag-only";
    const bool delete_only = argc == 2 && std::string_view(argv[1]) == "--delete-selection-only";
    const bool network_sidebar_only = argc == 2 && std::string_view(argv[1]) == "--network-sidebar-only";
    const bool compare_only = argc == 2 && std::string_view(argv[1]) == "--compare-only";
    if (FAILED(OleInitialize(nullptr))) return 2;
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    const auto output = std::filesystem::absolute(L"docs/validation/upstream-features-20261028/screenshots");
    if (!split_only && !file_drag_only && !delete_only && !network_sidebar_only && !compare_only) {
        std::filesystem::create_directories(output);
        SetEnvironmentVariableW(L"PULSE_TEST_DATA_DIR", output.c_str());
        SetEnvironmentVariableW(L"PULSE_TEST_CLOUD_SYNC", L"仅在线文档.txt=0;本地可用文档.txt=0;始终保留的文档.txt=0");
    }
    int failures = 0;
    const auto check = [&](bool ok, const char* name) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << std::endl;
        if (!ok) ++failures;
    };
    auto owned = std::make_unique<AppState>();
    auto& state = *owned;
    state.isolatedTest = true;
    state.shot.active = true;
    state.appPrefs.persist = state.places.persist = state.ctxMenuPrefs.persist = state.searchHistory.persist = false;
    state.showDetailsPanel = false;
    state.accentColor = ui::HexColor(0x0078D4);
    state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"Feature sync fixture",
        WS_POPUP, -20000, -20000, 1200, 900, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!state.hwnd || !state.compositor.Init(state.hwnd)) return 2;
    state.renderer.SetCompositor(&state.compositor);
    state.window_tabs.EnsureDefault();
    BindCurrentLayout(state);
    if (split_only || file_drag_only || delete_only || network_sidebar_only || compare_only) {
        SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
        state.compositor.RecreateTextFormats(state.scale);
        const int result = split_only ? CheckTabSplit(state) : compare_only ? CheckPaneComparison(state) :
            network_sidebar_only ? CheckNetworkSidebar(state) : delete_only ? CheckDeleteSelection(state) : CheckFileDrag(state);
        state.renderer.SetCompositor(nullptr);
        state.compositor.Shutdown();
        DestroyWindow(state.hwnd);
        state.hwnd = nullptr;
        owned.reset();
        OleUninitialize();
        return result;
    }
    auto* tab = ActiveTab(state);
    tab->current_path = L"C:\\PulseFixtureCloud";
    tab->view_mode = ui::ViewMode::Details;
    tab->loading = false;
    auto rows = std::make_shared<std::vector<fs::DirEntry>>(3);
    (*rows)[0].name = L"仅在线文档.txt";
    (*rows)[0].attrs = FILE_ATTRIBUTE_OFFLINE | fs::kAttrRecallOnDataAccess;
    (*rows)[1].name = L"本地可用文档.txt";
    (*rows)[1].attrs = FILE_ATTRIBUTE_ARCHIVE;
    (*rows)[2].name = L"始终保留的文档.txt";
    (*rows)[2].attrs = fs::kAttrPinned;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const uint64_t ticks = (static_cast<uint64_t>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    for (size_t i = 0; i < rows->size(); ++i) {
        auto& row = (*rows)[i];
        row.size = 1024 * (i + 1);
        const uint64_t time = ticks - (i + 2) * 864000000000ULL;
        row.mtime = {static_cast<DWORD>(time), static_cast<DWORD>(time >> 32)};
    }
    tab->SetSnapshot(rows);
    tab->SelectOnly(0);
    app::PublishCloudFilesRoots({tab->current_path});
    std::vector<ui::FluentMenuItem> menu;
    AppendCloudCommands(state, *tab, menu);
    const auto has = [&](int command) {
        return std::any_of(menu.begin(), menu.end(), [&](const auto& item) { return item.command == command; });
    };
    check(has(app::CmdCloudKeep) && has(app::CmdCloudFree) && has(app::CmdCloudDownload),
        "offline cloud selection exposes keep, free and explicit download commands");
    for (bool dark : {false, true}) for (float scale : {1.0f, 1.5f}) {
        const int width = scale > 1 ? 1000 : 1200;
        const int height = 900;
        state.scale = scale;
        state.darkMode = dark;
        state.renderer.SetScale(scale);
        state.compositor.RecreateTextFormats(scale);
        SetWindowPos(state.hwnd, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        state.compositor.Resize(width, height);
        auto frame = BuildVm(state, false);
        const auto rect = D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height));
        const auto theme = ui::MakeTheme(dark, state.accentColor);
        const auto prefix = std::wstring(dark ? L"dark-" : L"light-") + std::to_wstring(static_cast<int>(scale * 100));
        const auto draw = [&](const wchar_t* name) {
            state.compositor.Dc()->BeginDraw();
            state.renderer.Render(frame, rect, theme);
            check(SUCCEEDED(state.compositor.Dc()->EndDraw()), "feature frame draws successfully");
            check(bench::SaveSnapshot(state.compositor, output / (prefix + L"-" + name + L".png")),
                "feature screenshot captured");
        };
        const auto pane = state.renderer.ContentRect(rect.right, rect.bottom);
        check(frame.pane.cloud_status_column, "cloud root enables the production status column");
        const auto columns = state.renderer.DetailsColumns(pane, frame.pane);
        check(columns.cloud_width > 0 && columns.IndexOf(ui::MainRenderer::ColumnKind::Cloud) <
            columns.IndexOf(ui::MainRenderer::ColumnKind::Date),
            "cloud status appears before the modified date column");
        draw(L"cloud");
        POINT point{static_cast<LONG>(pane.right - 50 * scale), static_cast<LONG>(pane.bottom - 80 * scale)};
        const std::vector<std::wstring> sources{L"C:\\PulseSource\\file.txt"};
        const DWORD all = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        check(ResolveDropTarget(state, sources, point, 0x20, all) == DROPEFFECT_LINK &&
            !state.dropHeader && state.dropDestDir == tab->current_path,
            "Alt hover resolves to a shortcut in the destination pane");
        check(ResolveDropTarget(state, sources, point, MK_CONTROL | MK_SHIFT, all) == DROPEFFECT_LINK,
            "Ctrl+Shift hover preserves shortcut semantics");
        check(ResolveDropTarget(state, sources, point, MK_CONTROL, all) == DROPEFFECT_COPY,
            "Ctrl hover preserves explicit copying");
        ClearDropFeedback(state);
        frame.settings_open = true;
        frame.settings_page = 8;
        frame.settings_scroll = 0;
        frame.settings_transfer_status = l10n::Get(l10n::StringId::SettingsTransferDesc);
        frame.settings_transfer_pending = true;
        ui::fluent::Painter measuring(&state.compositor);
        measuring.SetScale(scale);
        measuring.BeginFrame(theme);
        auto settings = ui::MakeSettingsLayout(frame, rect, scale, state.renderer.TitleBarHeight(), 28 * scale, &measuring);
        frame.settings_scroll = (std::max)(0.0f, settings.transfer_card.top - settings.content.top - 20 * scale);
        settings = ui::MakeSettingsLayout(frame, rect, scale, state.renderer.TitleBarHeight(), 28 * scale, &measuring);
        bool actions_fit = true, hit_actions = true;
        for (int i = 0; i < 3; ++i) {
            const auto& action = settings.transfer_action[i];
            actions_fit &= action.left >= settings.transfer_card.left && action.right <= settings.transfer_card.right &&
                action.top >= settings.transfer_card.top && action.bottom <= settings.transfer_card.bottom &&
                action.bottom <= settings.content.bottom;
            const auto hit = state.renderer.HitTest(frame, rect, (action.left + action.right) / 2, (action.top + action.bottom) / 2);
            hit_actions &= hit.region == ui::HitTestResult::SettingsDiagnosticsAction && hit.index == i + 3;
        }
        check(actions_fit && hit_actions, "export, import and restore buttons fit and remain hit-testable");
        draw(L"settings-transfer");

        tab->current_path = kNetworkLocationsPath;
        state.places.PinNetwork(L"\\\\FixtureNAS\\Public", L"Fixture NAS");
        FillNetworkLocationsView(state, *tab);
        frame = BuildVm(state, false);
        const auto network_entry = [&](const std::wstring& path) {
            for (size_t i = 0; i < tab->EntryCount(); ++i)
                if (app::SameNetworkLocation(tab->EntryAt(i).full_path, path))
                    return !tab->EntryAt(i).change_type_text.Get().starts_with(L"\\\\?\\");
            return false;
        };
        check(network_entry(kConnectServerPath) && network_entry(L"\\\\FixtureNAS\\Public") && !tab->loading,
            "network page keeps connect and pinned locations available without provider I/O");
        draw(L"network-locations");

        tab->current_path.clear();
        tab->virtual_title.clear();
        tab->ClearBanner();
        const std::wstring phone_path = L"pulse:device:deadbeef0001";
        auto phone_rows = std::make_shared<std::vector<fs::DirEntry>>(1);
        auto& phone = phone_rows->front();
        phone.name = L"测试手机";
        phone.full_path = phone_path;
        phone.is_dir = true;
        phone.attrs = FILE_ATTRIBUTE_DIRECTORY;
        phone.pc_device = fs::kPcDevicePhone;
        tab->SetSnapshot(phone_rows);
        app::SidebarEntry phone_sidebar;
        phone_sidebar.label = phone.name;
        phone_sidebar.path = phone_path;
        phone_sidebar.glyph = L"\xE8EA";
        phone_sidebar.fallback = L"MTP";
        phone_sidebar.color = ui::HexColor(0x38BDF8);
        state.sidebar.drives = {phone_sidebar};
        frame = BuildVm(state, false);
        bool sidebar_phone = false;
        for (const auto& group : frame.sidebar) for (const auto& item : group.items)
            sidebar_phone |= item.path == phone_path;
        check(sidebar_phone && frame.pane.snapshot && frame.pane.snapshot->front().pc_device == fs::kPcDevicePhone,
            "phone rows are rendered in This PC and the sidebar");
        draw(L"phone");
        state.sidebar.drives.clear();
        tab->current_path = L"C:\\PulseFixtureCloud";
        tab->virtual_title.clear();
        tab->ClearBanner();
        tab->SetSnapshot(rows);
        tab->SelectOnly(0);
    }
    CancelNetworkLocations(state);
    CloseCloudTasks(state);
    state.renderer.SetCompositor(nullptr);
    state.compositor.Shutdown();
    DestroyWindow(state.hwnd);
    state.hwnd = nullptr;
    owned.reset();
    OleUninitialize();
    return failures ? 1 : 0;
}
