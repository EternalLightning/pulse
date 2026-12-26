// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../app/session.h"
#include "../app/tab_group_id.h"
#include "../app/places.h"
#include "../app/app_prefs.h"
#include "../app/app_prefs_save.h"
#include "../app/context_menu_prefs.h"
#include "../common/json_utils.h"
#include "../common/user_storage.h"
#include "../common/utf8_file.h"
#include <array>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <process.h>
#include <string_view>
#include <thread>
#include "places_tag_loading_cases.h"

static void CheckDeferredFolderPreferences(const std::filesystem::path& root, const auto& check) {
    using namespace pulse;
    app::AppPrefs prefs;
    const auto app_file = (root / L"app.json").wstring();
    const std::wstring folder = LR"(C:\fixture)";
    const auto persisted_preferences = [&] {
        app::AppPrefs saved;
        std::wstring json;
        if (ReadUtf8File(app_file, json)) saved.FromJson(json);
        return saved;
    };
    prefs.folder_views.Set(folder, ui::ViewMode::Tiles);
    prefs.ScheduleSave(1000);
    const auto due = prefs.SaveDeadline();
    prefs.SaveIfDue(1001);
    check(due > 1001 && GetFileAttributesW(app_file.c_str()) == INVALID_FILE_ATTRIBUTES,
        "folder view changes are deferred without writing preferences on the input path");
    const app::FolderSortPrefs sort{model::SortColumn::Size, model::SortDirection::Desc};
    const app::FolderGroupPrefs group{ui::GroupMode::Size, model::SortDirection::Asc};
    const std::array<float, 4> columns{160.f, 260.f, 380.f, 540.f};
    const auto layout = model::DefaultDetailsColumns();
    prefs.folder_views.Set(folder, ui::ViewMode::List);
    prefs.folder_views.SetSort(folder, sort.column, sort.direction);
    prefs.folder_views.SetGroup(folder, group.mode, group.direction);
    prefs.folder_views.SetColumns(folder, columns);
    prefs.folder_views.SetColumnLayout(folder, layout);
    prefs.ScheduleSave(1002);
    check(prefs.SaveDeadline() == due, "rapid folder changes share one bounded save deadline");
    prefs.SaveIfDue(due);
    const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    auto saved = persisted_preferences();
    while (saved.folder_views.Find(folder) != ui::ViewMode::List &&
            std::chrono::steady_clock::now() < timeout) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        saved = persisted_preferences();
    }
    check(saved.folder_views.Find(folder) == ui::ViewMode::List &&
        saved.folder_views.FindSort(folder) == sort && saved.folder_views.FindGroup(folder) == group &&
        saved.folder_views.FindColumns(folder) == columns && saved.folder_views.FindColumnLayout(folder) == layout &&
        prefs.SaveDeadline() == 0,
        "the background writer commits the latest folder view, sort, grouping and columns");
    prefs.folder_views.Set(folder, ui::ViewMode::Tiles);
    prefs.ScheduleSave(2000);
    prefs.SaveIfDue(prefs.SaveDeadline());
    prefs.folder_views.Set(folder, ui::ViewMode::Details);
    prefs.ScheduleSave(3000);
    prefs.row_height = 38;
    check(prefs.Save() && prefs.SaveDeadline() == 0, "an immediate preferences save cancels the redundant deadline");
    saved = persisted_preferences();
    check(saved.folder_views.Find(folder) == ui::ViewMode::Details && saved.row_height == 38,
        "the immediate save commits current general preferences and supersedes older folder snapshots");
    prefs.persist = false;
    prefs.ScheduleSave(4000);
    check(prefs.SaveDeadline() == 0, "isolated preferences do not schedule a background save");
    prefs.persist = true;
}

static int CheckRestartedPreferences(std::string_view name) {
    using namespace pulse;
    constexpr std::string_view prefix = "preferences-load-";
    if (!name.starts_with(prefix) ||
        name.substr(prefix.size()).find_first_not_of("0123456789-") != std::string_view::npos) return 2;
    const auto root = std::filesystem::absolute(L"bench_data") / name;
    if (!std::filesystem::is_regular_file(root / L"app.json")) return 2;
    storage::OverrideDefaultRootForTesting(root.wstring());
    app::AppPrefs prefs;
    prefs.persist = false; // Do not repair the user's startup registry entry.
    return prefs.Load() && prefs.theme_mode == 2 && prefs.address_search_current &&
        prefs.address_search_content && prefs.search_pinyin && prefs.duplicate_scan_scope == 1 &&
        prefs.duplicate_scan_drive == L"D:\\" ? 0 : 1;
}

static void CheckDeferredGeneralPreferences(const std::filesystem::path& root, const auto& check) {
    using namespace pulse;
    using namespace std::chrono;
    app::AppPrefs prefs;
    const auto wait_for = [](auto done) {
        const auto limit = steady_clock::now() + seconds(3);
        while (!done()) {
            if (steady_clock::now() >= limit) return false;
            std::this_thread::sleep_for(milliseconds(1));
        }
        return true;
    };
    static std::atomic<int> writes{0};
    app::SetAppPrefsWriteHookForTesting([] {
        ++writes;
        std::this_thread::sleep_for(milliseconds(20));
    });
    // Measure only caller time, including snapshot copy when the deadline fires.
    // Alternate the order and let each real atomic file replacement finish.
    std::array<double, 25> sync_ms{}, async_ms{};
    bool completed = true;
    for (size_t i = 0; i < sync_ms.size(); ++i) {
        for (int pass = 0; pass < 2; ++pass) {
            const bool deferred = (i % 2 == 0) == (pass == 0);
            prefs.theme_mode = i % 2 ? 1 : 2;
            const auto start = steady_clock::now();
            if (deferred) {
                prefs.ScheduleSave(1000);
                prefs.SaveIfDue(prefs.SaveDeadline());
            } else if (!prefs.Save()) completed = false;
            (deferred ? async_ms : sync_ms)[i] = duration<double, std::milli>(steady_clock::now() - start).count();
            if (deferred && !wait_for([] { return !app::HasUncommittedAppPrefs(); })) completed = false;
        }
    }
    std::ranges::sort(sync_ms);
    std::ranges::sort(async_ms);
    std::cout << "app.json delay_ms=20 n=25 sync_p50_ms=" << sync_ms[12] << " sync_p95_ms=" << sync_ms[23]
              << " deferred_p50_ms=" << async_ms[12] << " deferred_p95_ms=" << async_ms[23] << '\n';
    check(completed && writes == 50 && async_ms[12] < sync_ms[12],
        "deferred input and submission avoid waiting for the slow atomic write");

    prefs.theme_mode = 0;
    prefs.ScheduleSave(2000);
    prefs.SaveIfDue(prefs.SaveDeadline());
    check(wait_for([] { return writes >= 51; }), "old snapshot is in flight before rapid changes");
    for (int n = 0; n < 100; ++n) {
        prefs.theme_mode = n % 2 + 1;
        prefs.address_search_current = prefs.search_pinyin = prefs.address_search_content = n % 2 != 0;
        prefs.duplicate_scan_scope = n % 2;
        prefs.duplicate_scan_drive = n % 2 ? L"D:\\" : L"E:\\";
        prefs.ScheduleSave(3000 + n);
        if (n == 50) prefs.SaveIfDue(prefs.SaveDeadline());
    }
    check(prefs.SaveDeadline() && prefs.Save() && !prefs.SaveDeadline() && !app::HasUncommittedAppPrefs(),
        "exit flush commits the last change before its deadline and supersedes older snapshots");
    app::SetAppPrefsWriteHookForTesting(nullptr);
    wchar_t exe[32768]{};
    const auto length = GetModuleFileNameW(nullptr, exe, ARRAYSIZE(exe));
    check(length && length < ARRAYSIZE(exe) &&
        _wspawnl(_P_WAIT, exe, L"pulse_json_persistence_test", L"--prefs-restart-check",
            root.filename().c_str(), static_cast<const wchar_t*>(nullptr)) == 0,
        "fresh process loads final theme, search scope, pinyin and duplicate location");

    const auto file = root / L"app.json";
    std::wstring previous, retained;
    check(ReadUtf8File(file.wstring(), previous), "read last good snapshot before write failure");
    HANDLE lock = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    check(lock != INVALID_HANDLE_VALUE, "prevent atomic replacement in the isolated profile");
    if (lock == INVALID_HANDLE_VALUE) return;
    prefs.theme_mode = 1;
    prefs.ScheduleSave(4000);
    prefs.SaveIfDue(prefs.SaveDeadline());
    check(wait_for(app::TakeAppPrefsSaveFailure) && !app::TakeAppPrefsSaveFailure() &&
        app::HasUncommittedAppPrefs(), "failed background write reports once and remains unsaved");
    check(!prefs.Save(), "exit or transactional save reports a locked file");
    CloseHandle(lock);
    check(ReadUtf8File(file.wstring(), retained) && retained == previous,
        "failed writes retain the entire previous app.json");
    app::AppPrefs restored;
    restored.persist = false;
    check(prefs.Save() && !app::HasUncommittedAppPrefs() && !app::TakeAppPrefsSaveFailure() &&
        restored.Load() && restored.theme_mode == 1, "retry stores current values and clears the failure");
}

static void CheckPreferencesLoadProtection(const std::filesystem::path& root, const auto& check) {
    using namespace pulse;
    std::error_code error;
    const auto check_file = [&](auto& prefs, const wchar_t* filename, const std::wstring& valid) {
        const auto path = (root / filename).wstring();
        const auto load = [&] {
            // AppPrefs must not repair the user's startup registry entry in a fixture.
            prefs.persist = false;
            const bool loaded = prefs.Load();
            prefs.persist = true;
            return loaded;
        };
        check(!load() && prefs.Save(), "missing preferences permit first-run creation");
        for (const auto& damaged : {std::wstring(), std::wstring(L"{damaged"), std::wstring(L"[]")}) {
            check(WriteUtf8FileAtomic(path, damaged) && !load(),
                "empty, damaged and non-object preferences report load failure");
            std::wstring retained;
            check(!prefs.Save() && ReadUtf8File(path, retained) && retained == damaged,
                "failed preference load prevents automatic replacement");
        }
        check(WriteUtf8FileAtomic(path, valid), "write valid preferences before exclusive lock");
        HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL, nullptr);
        check(lock != INVALID_HANDLE_VALUE, "lock existing preferences against reads");
        if (lock != INVALID_HANDLE_VALUE) {
            check(!load(), "locked preference file reports load failure");
            CloseHandle(lock);
            std::wstring retained;
            check(!prefs.Save() && ReadUtf8File(path, retained) && retained == valid,
                "unlocking after failed load still preserves original preferences on save");
        }
        check(!prefs.FromJson(L"{damaged") && !prefs.Save(),
            "failed import does not clear load protection");
        check(load() && prefs.Save(), "successful reload restores preference saves");
        check(!prefs.FromJson(L"{damaged") && prefs.Save(),
            "failed import does not disable an otherwise healthy preference store");
        check(WriteUtf8FileAtomic(path, L"{damaged") && !load(),
            "prepare failed load before explicit reset");
        prefs.ResetToDefaults();
        check(prefs.Save(), "explicit reset permits replacing damaged preferences");
        check(WriteUtf8FileAtomic(path, L"{damaged") && !load() &&
            prefs.FromJson(valid) && prefs.Save(), "valid import permits replacing damaged preferences");
    };
    app::AppPrefs prefs;
    check_file(prefs, L"app.json", LR"({"row_height":42})");
    const auto file = (root / L"app.json").wstring();
    prefs.persist = false;
    const bool load_blocked = WriteUtf8FileAtomic(file, L"{broken") && !prefs.Load();
    prefs.persist = true;
    prefs.ScheduleSave(1000);
    std::wstring original;
    check(load_blocked && !prefs.SaveDeadline() && app::TakeAppPrefsSaveFailure() && app::AppPrefsSaveBlocked() &&
        !prefs.Save() && ReadUtf8File(file, original) && original == L"{broken",
        "load protection reports blocked changes and keeps damaged app.json intact");
    prefs.ResetToDefaults();
    check(prefs.Save() && !app::AppPrefsSaveBlocked() && !app::HasUncommittedAppPrefs(),
        "explicit reset clears the blocked save state");
    check(prefs.FromJson(LR"({"version":5,"toolbar_order":[186,2,3,4,6,5750,5,7,306]})") &&
        std::ranges::equal(prefs.toolbar_order, ui::kDefaultToolbarOrder),
        "existing default toolbar exposes the details panel");
    check(prefs.FromJson(LR"({"version":7,"toolbar_order":[186,2,3,4,6,5750,5,7,306]})") &&
        std::ranges::find(prefs.toolbar_order, 5800) == prefs.toolbar_order.end(),
        "explicitly removing the terminal remains saved");
    const int first_program = app::kToolbarProgramCommandFirst;
    prefs.toolbar_programs = {
        {first_program, LR"(C:\Program Files\我的工具.exe)"},
        {first_program + 1, LR"(\\server\share\My Shortcut.LNK)"},
        {first_program + 2, LR"(C:\orphan.exe)"},
        {first_program + 3, L"relative.exe"},
        {first_program + 4, LR"(C:\other.txt)"}
    };
    prefs.toolbar_order = {first_program + 1, 3, first_program, first_program + 3, first_program + 4};
    app::AppPrefs pinned;
    check(pinned.FromJson(prefs.ToJson()) &&
        pinned.toolbar_order == std::vector<int>{first_program + 1, 3, first_program} &&
        pinned.toolbar_programs == std::vector<app::ToolbarProgram>(
            prefs.toolbar_programs.begin(), prefs.toolbar_programs.begin() + 2),
        "toolbar programs retain Unicode paths and shortcut identities in mixed order, rejecting stale and invalid pins");
    pinned.ResetToDefaults();
    check(pinned.toolbar_programs.empty() && std::ranges::equal(pinned.toolbar_order, ui::kDefaultToolbarOrder),
        "reset removes external toolbar programs and restores built-in defaults");
    prefs.terminal_shell = ops::TerminalShell::PowerShell7;
    prefs.terminal_pwsh_path = LR"(C:\Custom PowerShell\pwsh.exe)";
    app::AppPrefs shell_prefs;
    check(shell_prefs.FromJson(prefs.ToJson()) && shell_prefs.terminal_shell == prefs.terminal_shell &&
        shell_prefs.terminal_pwsh_path == prefs.terminal_pwsh_path,
        "PowerShell 7 selection and executable round trip");
    check(shell_prefs.FromJson(LR"({"terminal_shell":9})") &&
        shell_prefs.terminal_shell == ops::TerminalShell::WindowsPowerShell && shell_prefs.terminal_pwsh_path.empty(),
        "legacy or invalid terminal settings use Windows PowerShell");
    app::ContextMenuPrefs menus;
    check_file(menus, L"context_menu.json", LR"({"categories":{"software":false}})");

    const auto path = (root / L"preferences.json").wstring();
    const auto legacy = (root / L"session.json").wstring();
    app::WindowSessionSnapshot loaded;
    bool saves_enabled = false;
    check(!app::LoadSessionPreferences(loaded, &saves_enabled) && saves_enabled &&
        app::SaveSessionPreferences(loaded), "missing window preferences permit first-run creation");
    const std::wstring valid = LR"({"sidebarHidden":3})";
    check(WriteUtf8FileAtomic(legacy, LR"({"sidebarHidden":1})") &&
        WriteUtf8FileAtomic(path, valid), "write independent current and legacy window preferences");
    for (const auto& damaged : {std::wstring(), std::wstring(L"{damaged"), std::wstring(L"[]")}) {
        check(WriteUtf8FileAtomic(path, damaged) &&
            !app::LoadSessionPreferences(loaded, &saves_enabled) && !saves_enabled,
            "invalid window preferences disable automatic saves without falling back to legacy");
        // The application recaptures a fresh snapshot when closing any window.
        const app::WindowSessionSnapshot captured;
        if (saves_enabled) app::SaveSessionPreferences(captured);
        std::wstring retained;
        check(ReadUtf8File(path, retained) && retained == damaged,
            "recaptured window defaults retain the shared load-failure protection");
    }
    check(WriteUtf8FileAtomic(path, valid), "restore window preferences before exclusive lock");
    HANDLE lock = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    check(lock != INVALID_HANDLE_VALUE, "lock existing window preferences against reads");
    if (lock != INVALID_HANDLE_VALUE) {
        check(!app::LoadSessionPreferences(loaded, &saves_enabled) && !saves_enabled,
            "locked window preferences disable automatic saves");
        CloseHandle(lock);
        if (saves_enabled) app::SaveSessionPreferences({});
        std::wstring retained;
        check(ReadUtf8File(path, retained) && retained == valid,
            "unlocking window preferences before exit preserves original values");
    }
    check(app::LoadSessionPreferences(loaded, &saves_enabled) && saves_enabled &&
        loaded.sidebar_hidden == 3, "successful window preference reload restores automatic saves");
    std::filesystem::remove(path, error);
    check(!error && app::LoadSessionPreferences(loaded, &saves_enabled) && saves_enabled &&
        loaded.sidebar_hidden == 1 && app::SaveSessionPreferences(loaded),
        "readable legacy window preferences can still migrate into their new file");
    std::filesystem::remove(path, error);
    check(!error && WriteUtf8FileAtomic(legacy, L"{damaged") &&
        !app::LoadSessionPreferences(loaded, &saves_enabled) && !saves_enabled,
        "unreadable legacy window preferences do not authorize saving fallback defaults");
}

static int RunAppPreferenceChecks(bool deferred) {
    using namespace pulse;
    int failures = 0;
    const auto check = [&](bool passed, const char* name) {
        std::cout << (passed ? "[PASS] " : "[FAIL] ") << name << '\n';
        failures += !passed;
    };
    const auto parent = std::filesystem::absolute(L"bench_data");
    const auto root = parent / (L"preferences-load-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error) return 2;
    storage::OverrideDefaultRootForTesting(root.wstring());
    if (deferred) {
        CheckDeferredFolderPreferences(root, check);
        CheckDeferredGeneralPreferences(root, check);
    } else CheckPreferencesLoadProtection(root, check);
    storage::OverrideDefaultRootForTesting(L"");
    const auto actual = std::filesystem::weakly_canonical(root, error);
    const auto expected_parent = std::filesystem::weakly_canonical(parent, error);
    if (!error && actual.parent_path() == expected_parent &&
        actual.filename().wstring().starts_with(L"preferences-load-"))
        std::filesystem::remove_all(actual, error);
    else check(false, "preferences fixture cleanup remains inside bench_data");
    check(!error, "preferences fixture cleaned without user preferences");
    return failures ? 1 : 0;
}

static int RunSessionPreferencesChecks() {
    using namespace pulse;
    int failures = 0;
    const auto check = [&](bool passed, const char* name) {
        std::cout << (passed ? "[PASS] " : "[FAIL] ") << name << '\n';
        failures += !passed;
    };
    const auto root = std::filesystem::absolute(L"bench_data") /
        (L"session-preferences-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    std::error_code fixture_error;
    std::filesystem::create_directories(root, fixture_error);
    if (fixture_error) {
        std::cerr << "[FAIL] create session preference fixture: error=" << fixture_error.value() << '\n';
        return 2;
    }
    storage::OverrideDefaultRootForTesting(root.wstring());
    const std::wstring legacy_undo = LR"("undo":[{"type":2,"sup":true,"dest":"","name":"renamed.txt","src":["C:\\fixture\\original.txt"]}],)";
    const std::wstring legacy_tray = LR"("tray":[{"move":true,"items":["C:\\fixture\\staged.txt"]}],)";
    const std::wstring legacy_json = LR"({"version":8,"sidebarHidden":1,"path":"C:\\retained","layoutTabs":[{"panes":[{"path":"C:\\retained"}]}],"undo":[{"type":2,"src":["C:\\fixture\\original.txt"]}],"tray":[{"move":true,"items":["C:\\fixture\\staged.txt"]}],"windows":[{"path":"C:\\retained","tray":[]}]})";
    check(WriteUtf8FileAtomic((root / L"session.json").wstring(), legacy_json),
        "write an isolated legacy session with a completed rename in undo history");
    app::WindowSessionSnapshot preferences;
    check(app::LoadSessionPreferences(preferences) && preferences.sidebar_hidden == 1 &&
        preferences.terminal_panel_width == static_cast<int>(ui::kTerminalWidthDip),
        "preferences migrate legacy settings without restoring navigation");
    const auto migrated_json = app::SessionPreferencesToJson(preferences);
    const json::Document migrated(migrated_json);
    check(migrated.Is(json::Kind::Object) && !migrated.Find(L"undo"),
        "legacy session undo history is discarded during preference migration");
    check(!migrated.Find(L"tray"), "legacy session staging tray is discarded during preference migration");
    std::wstring original_session;
    check(ReadUtf8File((root / L"session.json").wstring(), original_session),
        "capture the complete legacy session before saving preferences");
    preferences.sidebar_hidden = 2;
    preferences.terminal_panel_width = 610;
    check(app::SaveSessionPreferences(preferences), "save preferences into their separate file");
    std::wstring saved_session, saved_preferences;
    check(ReadUtf8File((root / L"session.json").wstring(), saved_session) && saved_session == original_session &&
        ReadUtf8File((root / L"preferences.json").wstring(), saved_preferences),
        "saving preferences preserves the complete session bytes");
    const json::Document doc(saved_preferences);
    check(doc.Is(json::Kind::Object) && !doc.Find(L"path") && !doc.Find(L"layoutTabs") && !doc.Find(L"windows"),
        "the preference schema contains no navigation state");
    check(!doc.Find(L"undo"), "saved preferences contain no undo history");
    check(!doc.Find(L"tray"), "saved preferences contain no staging tray");
    check(app::LoadSessionPreferences(preferences) && preferences.sidebar_hidden == 2 &&
        preferences.terminal_panel_width == 610,
        "the new preference file takes precedence over legacy values");
    auto legacy_preferences = saved_preferences;
    legacy_preferences.insert(legacy_preferences.find(L'{') + 1, legacy_undo + legacy_tray);
    check(WriteUtf8FileAtomic((root / L"preferences.json").wstring(), legacy_preferences) &&
        app::LoadSessionPreferences(preferences) && preferences.sidebar_hidden == 2 &&
        app::SaveSessionPreferences(preferences) &&
        ReadUtf8File((root / L"preferences.json").wstring(), saved_session) && saved_session == saved_preferences,
        "reopening old preferences forgets undo and staging tray while preserving other settings");
    preferences.sidebar_order.assign(json::kMaxDocumentChars / 2, 0);
    check(!app::SaveSessionPreferences(preferences) &&
        ReadUtf8File((root / L"preferences.json").wstring(), saved_session) && saved_session == saved_preferences,
        "oversized preferences fail before replacing the previous file");
    check(WriteUtf8FileAtomic((root / L"preferences.json").wstring(), L"{damaged") &&
        !app::LoadSessionPreferences(preferences),
        "a damaged new preference file does not silently resurrect legacy values");
    std::filesystem::remove_all(root);
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
    if (argc == 3 && std::string_view(argv[1]) == "--prefs-restart-check")
        return CheckRestartedPreferences(argv[2]);
    if (argc == 2 && std::string_view(argv[1]) == "--deferred-app-preferences")
        return RunAppPreferenceChecks(true);
    if (argc == 2 && std::string_view(argv[1]) == "--preferences-load-protection")
        return RunAppPreferenceChecks(false);
    if (argc == 2 && std::string_view(argv[1]) == "--session-preferences")
        return RunSessionPreferencesChecks();
    if (argc == 2 && std::string_view(argv[1]) == "--places-tags-load")
        return RunPlacesTagLoadingCases();
    using namespace pulse;
    int failures = 0;
    auto check = [&](bool ok, const char* name) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << name << '\n'; failures += !ok;
    };
    if (argc == 2 && std::string_view(argv[1]) == "--folder-size-preferences") {
        app::AppPrefs prefs;
        check(prefs.auto_folder_size && prefs.FromJson(L"{}") && prefs.auto_folder_size,
            "new and legacy preferences keep automatic folder size enabled");
        prefs.auto_folder_size = false;
        const app::FolderSortPrefs this_pc{ui::SortColumn::Name, ui::SortDirection::Desc};
        const app::FolderSortPrefs folder{ui::SortColumn::Mtime, ui::SortDirection::Asc};
        const auto path = LR"(C:\fixture)";
        check(prefs.folder_views.SetSort(L"", this_pc.column, this_pc.direction) &&
            prefs.folder_views.SetSort(path, folder.column, folder.direction),
            "This PC and an ordinary directory accept independent sort preferences");
        app::AppPrefs loaded;
        check(loaded.FromJson(prefs.ToJson()) && !loaded.auto_folder_size &&
            loaded.folder_views.FindSort(L"") == this_pc && loaded.folder_views.FindSort(path) == folder,
            "disabled automatic size and separate sort preferences survive JSON round trip");
        loaded.ResetToDefaults();
        check(loaded.auto_folder_size && !loaded.folder_views.FindSort(L""),
            "reset restores automatic folder size and the default This PC sort");
        return failures ? 1 : 0;
    }
    {
        app::WindowTabs tabs;
        const int maximum = (std::numeric_limits<int>::max)();
        tabs.tab_groups = {{maximum, L"maximum", 0, false}, {1, L"first", 0, false}};
        tabs.next_tab_group_id = app::NextTabGroupId(maximum);
        check(tabs.next_tab_group_id == 1 && app::AllocateTabGroupId(tabs) == 2,
              "INT_MAX group counter wraps without colliding with an existing group");
        tabs.tab_groups.clear();
        tabs.next_tab_group_id = maximum;
        check(app::AllocateTabGroupId(tabs) == maximum && tabs.next_tab_group_id == 1 &&
              app::AllocateTabGroupId(tabs) == 1,
              "group allocation safely wraps after INT_MAX");
        tabs.next_tab_group_id = -1;
        tabs.tab_groups.push_back({1, L"first", 0, false});
        check(app::AllocateTabGroupId(tabs) == 2,
              "group allocation normalizes invalid counters and skips occupied IDs");
    }
    if (argc == 2 && std::string_view(argv[1]) == "--tab-group-id") return failures ? 1 : 0;
    const auto parent = std::filesystem::current_path() / L"bench_data";
    const auto root = parent / (L"json-persistence-" + std::to_wstring(GetCurrentProcessId()) +
                               L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    storage::OverrideDefaultRootForTesting(root.wstring());
    {
        const std::wstring old_session = LR"({"version":7,"left":1,"top":2,"right":800,"bottom":600,"path":"C:\\old","tray":[],"undo":[],"layoutTabs":[{"title":"legacy","panes":[{"path":"C:\\pane","view":"details","cols":"0,0,0"}]}]})";
        check(WriteUtf8FileAtomic((root / L"session.json").wstring(), old_session), "write isolated actual legacy session shape");
        app::WindowSessionSnapshot loaded;
        check(app::LoadSessionPreferences(loaded) && loaded.window_rect.left == 1,
              "legacy session preferences remain readable alongside ignored navigation");
        check(WriteUtf8FileAtomic((root / L"session.json").wstring(),
              LR"({"child":{"left":999,"path":"fake"},"left":5,"path":"real","tray":[],"undo":[]})") &&
              app::LoadSessionPreferences(loaded) && loaded.window_rect.left == 5,
              "production preference migration selects root members over nested pseudo-state");
        check(WriteUtf8FileAtomic((root / L"session.json").wstring(), LR"({"left":truejunk})") &&
              !app::LoadSessionPreferences(loaded) && loaded.window_rect.left == 5,
              "damaged legacy preferences rejected before replacing current snapshot");
        const std::wstring tray_json = LR"([{"move":false,"items":["C:\\fixture\\\u6C49\uD83D\uDE00\b\f"]}])";
        app::StagingTray tray;
        std::wstring serialized;
        check(tray.FromJson(tray_json), "session tray reader accepts complete Unicode/control escapes");
        tray.ToJson(serialized);
        const json::Document tray_doc(serialized);
        check(tray_doc.Is(json::Kind::Array) && !tray_doc.Root().children.empty() &&
              json::Strings(tray_doc.Root().children[0].Find(L"items"))[0].ends_with(L"汉\U0001F600\b\f"),
              "tray writer preserves decoded path text without malformed JSON");
        app::AppPrefs prefs;
        check(prefs.FromJson(LR"({"nested":{"row_height":100,"show_hidden_files":true},"row_height":34,"show_hidden_files":false})") &&
              prefs.row_height == 34 && !prefs.show_hidden_files,
              "prefs read direct members without borrowing nested values");
        check(prefs.FromJson(LR"({"row_height":999999999999999999})") && prefs.row_height == 34 &&
              !prefs.FromJson(LR"({"show_hidden_files":truefalse})"),
              "prefs integer overflow falls back and bad bool token rejects document");
        app::ContextMenuPrefs menus;
        check(menus.FromJson(LR"({"categories":{"software":false},"items":{"key}brace":{"enabled":false}},"seen":[{"key":"key}brace","text":"name}brace","category":"software"}]})") &&
              !menus.software && menus.item_enabled.contains(L"key}brace") && !menus.item_enabled[L"key}brace"],
              "context-menu structured object lookup survives braces in escaped keys and labels");

        const std::wstring legacy_places = LR"({"active_workspace":0,"workspaces":[{"name":"name} ] \"workspaces\"","root":"C:\\legacy","panes":["C:\\legacy"],"views":["details"]}],"tags":[{"id":"legacy","name":"legacy}tag","rgb":0xEF4444,"paths":[]}],"starred_items":[{"path":"C:\\starred","kind":"folder","badge":"badge}end","rgb":0x0078D4}]})";
        const std::wstring legacy_tags = LR"({"tags":[{"id":"legacy","name":"legacy}tag","rgb":0xEF4444,"paths":[]}]})";
        check(WriteUtf8FileAtomic((root / L"places.json").wstring(), legacy_places) &&
              WriteUtf8FileAtomic((root / L"tags.json").wstring(), legacy_tags), "write isolated actual Places hex-color legacy data");
        {
            model::PlacesCatalog places;
            check(places.Load() && places.workspaces.size() == 1 && places.tags.size() == 1 &&
                  places.tags[0].rgb == 0xEF4444 && places.starred_items.size() == 1 &&
                  places.starred_items[0].badge_rgb == 0x0078D4,
                  "production Places loader preserves old hex colors and braces inside names");
            check(places.Save() && places.FlushPendingSave(true), "save migrated Places values through production writer");
            std::wstring text;
            check(ReadUtf8File((root / L"places.json").wstring(), text) && json::Document(text).Is(json::Kind::Object),
                  "new Places save emits standard JSON numeric colors");
        }
    }
    storage::OverrideDefaultRootForTesting(L"");
    std::error_code error;
    const auto actual = std::filesystem::weakly_canonical(root, error);
    if (error) std::cout << "[INFO] fixture canonical error=" << error.value() << '\n';
    const auto expected_parent = std::filesystem::weakly_canonical(parent, error);
    if (!error && actual.parent_path() == expected_parent &&
        actual.filename().wstring().starts_with(L"json-persistence-")) std::filesystem::remove_all(actual, error);
    else {
        std::wcout << L"[INFO] cleanup root=" << root.wstring() << L" actual=" << actual.wstring()
                   << L" expected parent=" << expected_parent.wstring() << L" error=" << error.value() << L'\n';
        check(false, "isolated fixture cleanup path stayed within bench_data");
    }
    check(!error, "isolated configuration fixture cleaned without user settings");
    return failures ? 1 : 0;
}
