// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/app_internal.h"
#include "../app/command_catalog.h"
#include "../app/context_menu.h"
#include <cstdio>
#include <filesystem>
#include <fstream>

inline int RunRenameSequenceChecks() {
    using namespace pulse;
    int failures = 0;
    const auto check = [&](bool ok, const char* message) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", message);
        if (!ok) ++failures;
        return ok;
    };
    const auto fixture = std::filesystem::absolute(std::filesystem::path(L"bench_data") /
        (L"rename-sequence-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    std::error_code error;
    if (!check(std::filesystem::create_directory(fixture, error), "create isolated rename directory")) return 1;
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.ctxMenuPrefs.persist = s.places.persist = s.searchHistory.persist = false;
    s.hwnd = CreateWindowExW(0, L"STATIC", L"Rename sequence", WS_OVERLAPPEDWINDOW,
        -30000, -30000, 960, 640, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (check(s.hwnd && s.compositor.Init(s.hwnd), "initialize isolated rename editor")) {
        s.compositor.RecreateTextFormats(s.scale);
        s.renderer.SetCompositor(&s.compositor);
        s.window_tabs.NewTab(fixture.wstring());
        s.pane = s.window_tabs.Active()->FocusedPane();
        ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);
        s.ops.Start([] {});
        auto& tab = *ActiveTab(s);
        tab.loading = false;
        tab.group_mode = ui::GroupMode::None;
        tab.filter_text = L"*.txt";
        auto entries = std::make_shared<std::vector<fs::DirEntry>>(5);
        entries->at(0).name = L"alpha.txt";
        entries->at(1).name = L"beta.bin";
        entries->at(2).name = L"hidden.txt";
        entries->at(2).attrs = FILE_ATTRIBUTE_HIDDEN;
        entries->at(3).name = L"next.txt";
        entries->at(4).name = L"other.txt";
        tab.SetSnapshot(entries);
        const auto open = [&](int index) {
            tab.SelectOnly(index);
            ShowRenameOverlay(s);
        };
        const auto editing = [&](int index) {
            wchar_t name[128]{};
            GetWindowTextW(s.hwndRenameEdit, name, ARRAYSIZE(name));
            return s.renameIndex == index && tab.selected_index == index && GetFocus() == s.hwndRenameEdit &&
                tab.EntryAt(index).name == name && tab.SelectedCount() == 1;
        };
        const auto key = [&](UINT vk, bool shift = false) {
            BYTE original[256]{}, keys[256]{};
            if (!GetKeyboardState(original)) return false;
            if (shift) keys[VK_SHIFT] = 0x80;
            if (!SetKeyboardState(keys)) return false;
            SendMessageW(s.hwndRenameEdit, WM_KEYDOWN, vk, 1);
            return SetKeyboardState(original) != FALSE;
        };
        open(0);
        const HWND composing = s.hwndRenameEdit;
        SendMessageW(composing, WM_IME_STARTCOMPOSITION, 0, 0);
        // The shared IME transaction temporarily removes the selected stem until cancellation.
        const auto composing_key = [&](UINT vk) {
            if (!key(vk)) return false;
            wchar_t text[128]{};
            GetWindowTextW(composing, text, ARRAYSIZE(text));
            return s.hwndRenameEdit == composing && GetFocus() == composing && s.renameIndex == 0 &&
                tab.selected_index == 0 && tab.SelectedCount() == 1 && std::wstring_view(text) == L".txt" &&
                !s.ops.HasPendingFileOperations() && !s.ops.Status().completed_ops;
        };
        check(composing_key(VK_TAB), "IME Tab leaves the composing rename editor and suffix intact");
        check(composing_key(VK_RETURN), "IME Enter does not submit a partial rename");
        check(composing_key(VK_ESCAPE), "IME Escape does not close the rename editor");
        SendMessageW(composing, WM_IME_ENDCOMPOSITION, 0, 0);
        DWORD from = 0, to = 0;
        SendMessageW(composing, EM_GETSEL, reinterpret_cast<WPARAM>(&from), reinterpret_cast<LPARAM>(&to));
        check(editing(0) && from == 0 && to == 5, "cancelled IME restores the full name and stem selection");
        check(key(VK_TAB) && editing(3) && !s.ops.HasPendingFileOperations(),
            "unchanged Tab skips hidden and filtered rows without a file operation");
        check(key(VK_TAB, true) && editing(0), "Shift+Tab follows reverse visible order");
        check(key(VK_TAB, true) && editing(4) && key(VK_TAB) && editing(0), "both directions wrap once");
        const app::CommandShortcutOverride binding[] = {{app::CmdRenameNext, {VK_F12}}};
        app::ConfigureCommandShortcuts(binding);
        check(key(VK_TAB) && editing(0) && key(VK_F12) && editing(3), "rename honors a remapped key");
        app::ConfigureCommandShortcuts({});
        check(key(VK_ESCAPE) && s.renameIndex < 0 && GetFocus() == s.hwnd, "Escape ends the sequence");
        tab.filter_text = L"alpha.txt";
        open(0);
        check(key(VK_TAB) && s.renameIndex < 0, "a single visible item commits and exits");
        tab.filter_text = L"*.txt";

        const auto source = fixture / L"alpha.txt", target = fixture / L"zulu.txt";
        std::ofstream(source) << "rename";
        std::ofstream(fixture / L"next.txt") << "next";
        open(0);
        SetWindowTextW(s.hwndRenameEdit, L"zulu.txt");
        check(key(VK_TAB) && s.renameIndex < 0 && s.renameStep.task != 0, "wait for the actual rename");
        const auto deadline = GetTickCount64() + 10000;
        while (s.ops.HasPendingFileOperations() && GetTickCount64() < deadline) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            MsgWaitForMultipleObjectsEx(0, nullptr, 10, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        const auto status = s.ops.Status();
        const auto completed = s.ops.DrainCompletions();
        if (check(completed.size() == 1 && std::filesystem::exists(target) && !std::filesystem::exists(source),
                  "Tab commits one disk rename")) {
            const auto step = s.renameStep;
            auto reordered = std::make_shared<std::vector<fs::DirEntry>>(3);
            reordered->at(0).name = L"next.txt";
            reordered->at(1).name = L"other.txt";
            reordered->at(2).name = L"zulu.txt";
            tab.SetSnapshot(reordered);
            tab.SelectOnly(2);
            ContinueRenameSequence(s, status, completed);
            check(editing(0) && !s.renameStep.task, "completion follows the original neighbor after a resort");
            auto patched = std::make_shared<std::vector<fs::DirEntry>>(*reordered);
            std::swap(patched->at(0), patched->at(1));
            tab.SetSnapshot(patched);
            tab.SelectOnly(1);
            LayoutRenameOverlay(s);
            check(editing(1), "a watcher reorder keeps the active editor on its selected path");
            HideRenameOverlay(s, false);
            tab.SelectOnly(2);
            s.renameStep = step;
            ++tab.navigation_revision;
            ContinueRenameSequence(s, status, completed);
            check(s.renameIndex < 0 && !s.renameStep.task, "late success cannot reopen after navigation");
            s.renameStep = step;
            s.renameStep.navigation = tab.navigation_revision;
            ContinueRenameSequence(s, status, {});
            check(s.renameIndex < 0 && !s.renameStep.task, "no successful rename means no continuation");
        } else {
            std::fwprintf(stderr, L"rename operation error: %ls\n", status.last_error.c_str());
        }
        HideRenameOverlay(s, false);
        // Only deliver synthetic MTP receipts. Never submit a request to an attached device.
        tab.current_path = L"pulse:device:0123456789ab\\Internal shared storage";
        tab.filter_text.clear();
        auto device = std::make_shared<std::vector<fs::DirEntry>>(2);
        device->at(0).name = L"a.txt";
        device->at(1).name = L"b.txt";
        for (auto& row : *device) {
            row.full_path = tab.current_path + L"\\" + row.name;
            row.device_actions = fs::DeviceRename;
            row.shell_id = row.name;
        }
        tab.SetSnapshot(device);
        tab.SelectOnly(0);
        s.renameEditPath = device->at(0).full_path;
        const auto request = std::make_shared<std::atomic<uint32_t>>(71);
        s.renameStep = {0, tab.network_identity, tab.navigation_revision, 1, device->at(1).full_path, request};
        const auto pending = s.renameStep;
        check(!ContinueDeviceRenameSequence(s, {S_OK, false, tab.current_path, {L"c.txt"}, 72}) &&
            s.renameStep.device_request && s.renameIndex < 0, "unrelated MTP completion leaves the request pending");
        check(!ContinueDeviceRenameSequence(s, {E_ABORT, true, {}, {}, 71}) && !s.renameStep.device_request &&
            s.renameIndex < 0, "cancelled MTP rename ends the sequence");
        s.renameStep = pending;
        check(ContinueDeviceRenameSequence(s, {S_OK, false, tab.current_path, {L"c.txt"}, 71}) &&
            editing(1) && !s.renameStep.device_request, "matching MTP success opens the intended neighbor");
        HideRenameOverlay(s, false);
        s.ops.Stop();
    }
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    if (s.hwnd) DestroyWindow(s.hwnd);
    s.hwnd = s.hwndRenameEdit = nullptr;
    owned.reset();
    for (const auto* name : {L"alpha.txt", L"next.txt", L"zulu.txt"})
        std::filesystem::remove(fixture / name, error);
    check(std::filesystem::remove(fixture, error), "remove isolated rename directory");
    return failures ? 1 : 0;
}
