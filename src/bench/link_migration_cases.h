// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../app/link_creation_tool.h"
#include "../ops/link_migration.h"
#include <fstream>

inline void RunLinkMigrationCases(pulse::AppState& state, const std::filesystem::path& output,
    const std::function<void(bool, const char*)>& check) {
    using namespace pulse;
    namespace files = std::filesystem;
    using H = ui::HitTestResult;
    OpenSettingsTab(state, 12);
    const auto rect = [&] {
        return D2D1::RectF(0, 0, static_cast<float>(state.compositor.Width()), static_cast<float>(state.compositor.Height()));
    };
    const auto form = [&](int card = ui::LinkMigrationCard) { return BuildVm(state, false).settings_link_creation[card]; };
    const auto control = [&](int index, int card = ui::LinkMigrationCard) {
        for (const auto& item : state.renderer.SettingsControls(BuildVm(state, false), rect()))
            if (item.region == H::SettingsCreateLink && item.index == index && item.sub_index == card) return item;
        return H{};
    };
    const auto click = [&](int index, int card = ui::LinkMigrationCard) {
        const auto bounds = control(index, card).control_bounds;
        const int x = static_cast<int>((bounds.left + bounds.right) / 2);
        const int y = static_cast<int>((bounds.top + bounds.bottom) / 2);
        const auto hit = state.renderer.HitTest(BuildVm(state, false), rect(), static_cast<float>(x), static_cast<float>(y));
        check(hit.region == H::SettingsCreateLink && hit.index == index && hit.sub_index == card,
            "link control hit matches its card and painted bounds");
        check(BeginSettingsPointer(state, hit) && EndSettingsPointer(state, x, y), "activate link control by mouse");
    };
    const auto enter = [&](int index, const std::wstring& path, int card = ui::LinkMigrationCard) {
        FocusLinkCreationPath(state, control(ui::LinkTargetPath + index, card));
        const HWND edit = GetDlgItem(state.hwnd, 0x1800 + 2 * card + index);
        check(edit && SetWindowTextW(edit, path.c_str()) && SyncLinkCreationEdit(state, edit) &&
            form(card).paths[index] == path, "native edit synchronizes the correct path and card");
        return edit;
    };
    const auto wait_result = [&](int card) {
        const auto deadline = GetTickCount64() + 20000;
        while (form(card).pending && GetTickCount64() < deadline) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_LINK_CREATION_RESULT) ApplyLinkCreationResults(state, msg.wParam);
                else DispatchMessageW(&msg);
            }
            if (form(card).pending) MsgWaitForMultipleObjects(0, nullptr, FALSE, 100, QS_ALLINPUT);
        }
        return form(card);
    };
    check(!form(ui::LinkManualCard).ready && !form().ready &&
        control(ui::LinkTypeChoice, ui::LinkManualCard).region == H::SettingsCreateLink &&
        control(ui::LinkTypeChoice).region == H::None && control(ui::LinkBrowseSourceFolder).region == H::SettingsCreateLink,
        "manual type and migration folder picker are displayed together on separate cards");
    enter(0, L"relative.txt", ui::LinkManualCard);
    enter(1, L"C:\\Links\\new.txt", ui::LinkManualCard);
    check(form(ui::LinkManualCard).ready && form().paths[0].empty() && !form().ready,
        "a complete manual draft leaves migration empty");
    enter(0, L"C:\\");
    enter(1, L"D:\\");
    check(!form().ready && form().error && !form(ui::LinkManualCard).error, "drive root warning belongs to migration only");
    enter(0, L"\"C:\\Projects\\项目 A\\\"");
    check(form().ready && form(ui::LinkManualCard).paths[0] == L"relative.txt" &&
        form(ui::LinkManualCard).paths[1] == L"C:\\Links\\new.txt", "both drafts survive edits to either card");
    click(ui::LinkTargetPath, ui::LinkManualCard);
    state.settings_input.focus = control(ui::LinkCreate, ui::LinkManualCard);
    state.settings_input.keyboard = true;
    SetFocus(state.hwnd);
    check(HandleSettingsKey(state, VK_TAB, 0) && state.settings_input.focus.index == ui::LinkTargetPath &&
        state.settings_input.focus.sub_index == ui::LinkMigrationCard, "Tab moves from the first action to the second card");
    SetFocus(state.hwnd);
    state.settings_input = {};
    const auto capture = [&](bool dark, const wchar_t* name) {
        auto vm = BuildVm(state, false);
        vm.dark = dark;
        state.compositor.Dc()->BeginDraw();
        state.renderer.Render(vm, rect(), ui::MakeTheme(dark, ui::HexColor(0x0078D4)));
        check(SUCCEEDED(state.compositor.Dc()->EndDraw()) && bench::SaveSnapshot(state.compositor, output / name),
            "capture two link settings cards");
    };
    const auto check_hits = [&](int card) {
        const auto vm = BuildVm(state, false);
        int count = 0;
        for (const auto& item : state.renderer.SettingsControls(vm, rect())) {
            if (item.region != H::SettingsCreateLink || item.sub_index != card) continue;
            ++count;
            const auto& r = item.control_bounds;
            const auto hit = state.renderer.HitTest(vm, rect(), (r.left + r.right) / 2, (r.top + r.bottom) / 2);
            check(hit.region == item.region && hit.index == item.index && hit.sub_index == card &&
                r.right <= rect().right && r.bottom <= rect().bottom, "card controls hit at normal and narrow widths");
        }
        check(count == 6, "each card has its own six controls without a mode switch");
    };
    for (const bool narrow : {false, true}) {
        const float scale = narrow ? 1.5f : 1.0f;
        l10n::SetLanguage(narrow ? L"en-US" : L"zh-CN");
        state.scale = scale;
        state.renderer.SetScale(scale);
        state.compositor.RecreateTextFormats(scale);
        state.renderer.InvalidateTypography();
        state.compositor.Resize(narrow ? 930 : 1100, 900);
        auto vm = BuildVm(state, false);
        ui::fluent::Painter painter(&state.compositor);
        painter.SetScale(scale);
        const auto layout = ui::MakeSettingsLayout(vm, rect(), scale, state.renderer.TitleBarHeight(), 28 * scale,
            &painter, state.renderer.EffectiveSidebarWidth(rect().right));
        const auto& first = layout.link_cards[ui::LinkManualCard];
        const auto& second = layout.link_cards[ui::LinkMigrationCard];
        check(first.bounds.bottom < second.bounds.top && first.path[0].bottom < first.hint.top &&
            second.title.bottom < second.hint.top && second.hint.bottom < second.path_label[0].top,
            "migration description sits under its title and the relative path hint stays with the manual path");
        capture(narrow, narrow ? L"link-cards-dark-150-top.png" : L"link-cards-light-100.png");
        check_hits(ui::LinkManualCard);
        if (narrow) {
            const auto maximum = state.renderer.SettingsMaxScroll(vm, rect().right, rect().bottom);
            const auto destination = state.renderer.SettingsDestinationOffset(vm,
                static_cast<int>(l10n::StringId::SettingsLinkMigration), rect().right, rect().bottom);
            check(maximum > 0 && destination > 0, "settings search targets the lower card");
            const auto tick = [&](int elapsed) {
                state.scrollLastUpdateTime -= std::chrono::milliseconds(elapsed);
                UpdateSmoothScroll(state);
            };
            HandleSettingsKey(state, VK_END, 0);
            tick(16);
            if (state.renderer.MotionEnabled()) {
                const auto mid = state.settings.scroll();
                check(mid > 0 && mid < maximum, "scrolling to migration has an intermediate position");
                HandleSettingsKey(state, VK_HOME, 0);
                tick(16);
                check(state.settings.scroll() < mid, "scroll direction reverses from the visible position");
                HandleSettingsKey(state, VK_END, 0);
                tick(3000);
            }
            check(!state.scrollAnimating && std::abs(state.settings.scroll() - maximum) < 1,
                "keyboard scrolling reaches the second card and stops");
            state.settings.SetScroll(destination, maximum);
            capture(true, L"link-cards-dark-150-bottom.png");
        }
        check_hits(ui::LinkMigrationCard);
    }
    l10n::SetLanguage(L"zh-CN");
    state.settings.SetScroll(0, 0);
    check(state.worker.Start([](app::WorkResult) {}), "manual link worker starts");
    const auto self = (output / L"self-link.txt").wstring();
    enter(0, self, ui::LinkManualCard);
    const auto manual = enter(1, self, ui::LinkManualCard);
    SendMessageW(manual, WM_KEYDOWN, VK_RETURN, 0);
    check(form(ui::LinkManualCard).pending && !form().pending && form().ready, "Enter submits only the focused card");
    check(wait_result(ui::LinkManualCard).error && form().status.empty() && !files::exists(self),
        "manual error stays on the first card and leaves migration untouched");
    state.worker.Stop();
    const auto maximum = state.renderer.SettingsMaxScroll(BuildVm(state, false), rect().right, rect().bottom);
    state.settings.SetScroll(maximum, maximum);
    std::atomic_bool cancel_next{false};
    state.ops.Start([&] {
        const auto status = state.ops.Status();
        if (status.phase == ops::OpPhase::Running && cancel_next.exchange(false))
            state.ops.CancelTask(status.task_id);
    });
    const auto run = [&](const files::path& source, const files::path& destination, bool keyboard = false) {
        enter(0, source.native());
        const auto edit = enter(1, destination.native());
        if (keyboard) SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        else click(ui::LinkCreate);
        check(form().pending && control(ui::LinkCreate).region == H::None &&
            control(ui::LinkTargetPath).region == H::None && control(ui::LinkTargetPath, ui::LinkManualCard).region != H::None,
            "pending operation blocks duplicate submissions and edits only in the migration card");
        SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
        const auto result = wait_result(ui::LinkMigrationCard);
        check(form(ui::LinkManualCard).error, "migration result does not replace the manual error");
        const auto status = state.ops.Status();
        check(!result.pending && !result.status.empty() && IsLinkMigrationTask(state, status.task_id),
            "migration returns a result to the originating settings page");
        std::printf("[INFO] task %llu, HRESULT 0x%08lx\n", status.task_id, static_cast<unsigned long>(status.failure_hr));
        return !result.pending && !result.error && status.phase == ops::OpPhase::Completed;
    };
    const auto id = L"link-migration-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    const auto root = output / id;
    const auto dest = root / L"dest";
    const auto folder = root / L"目录 A";
    const auto file = root / L"test file.txt";
    const auto moved_file = dest / file.filename();
    const auto moved_folder = dest / folder.filename();
    const auto matches = [](const files::path& a, const files::path& b) {
        std::error_code ec;
        return files::equivalent(a, b, ec);
    };
    files::create_directories(folder / L"child");
    files::create_directories(dest);
    std::ofstream(folder / L"child" / L"nested.txt") << "nested";
    std::ofstream(file) << "source";
    std::ofstream(moved_file) << "different data";
    check(!run(file, dest) && files::file_size(moved_file) == 14 && files::file_size(file) == 6,
        "collision never overwrites the destination or source");
    files::remove(moved_file);
    check(!run(file, root) && files::file_size(file) == 6, "reject the original parent folder");
    check(!run(file, root / L"absent") && files::file_size(file) == 6, "reject a missing destination");
    cancel_next.store(true);
    check(!run(file, dest) && state.ops.Status().phase == ops::OpPhase::Cancelled &&
        !files::exists(moved_file) && files::file_size(file) == 6, "cancelling before Shell dispatch leaves the source intact");
    check(!run(folder, folder / L"child") && files::exists(folder / L"child" / L"nested.txt"),
        "reject move into descendant");
    const auto alias = root / L"alias";
    check(!ops::CreateFileSystemLink(ops::LinkType::Junction, alias.native(), (folder / L"child").native()) &&
        !run(folder, alias), "reject descendant reached through junction");
    check(!run(alias, dest) && files::exists(alias / L"nested.txt"), "reject an existing junction as the source");
    RemoveDirectoryW(alias.c_str());
    files::create_directory(moved_folder);
    check(!run(folder, dest) && files::is_empty(moved_folder) && files::exists(folder / L"child" / L"nested.txt"),
        "existing destination tree must not be merged");
    files::remove(moved_folder);
    const auto move = [](const std::wstring& from, const std::wstring& to, const FileIdentity& expected) -> HRESULT {
        FileIdentity id_at_source;
        if (!ReadPathFileIdentity(from, id_at_source) || id_at_source != expected)
            return HRESULT_FROM_WIN32(ERROR_FILE_INVALID);
        return MoveFileW(from.c_str(), to.c_str()) ? S_OK : HRESULT_FROM_WIN32(GetLastError());
    };
    const auto redirected = root / L"redirected";
    const auto route = root / L"destination-link";
    const auto migrating = root / L"route-test";
    files::create_directory(redirected);
    files::create_directory(migrating);
    std::ofstream(migrating / L"content") << "original";
    check(ops::CreateFileSystemLink(ops::LinkType::Junction, route.native(), dest.native()) == ERROR_SUCCESS,
        "create isolated migration destination junction");
    bool attempted = false, removed = false;
    const auto pinned = ops::MigrateWithLink(migrating.native(), route.native(),
        [&](const std::wstring& from, const std::wstring& to, const FileIdentity& expected) {
            attempted = true;
            removed = RemoveDirectoryW(route.c_str()) != FALSE;
            if (removed) ops::CreateFileSystemLink(ops::LinkType::Junction, route.native(), redirected.native());
            return move(from, to, expected);
        });
    check(attempted && !removed && SUCCEEDED(pinned.hr) && files::is_empty(redirected) &&
        matches(migrating / L"content", dest / migrating.filename() / L"content"),
        "migration pins the selected junction through movement and link publication");
    if (SUCCEEDED(pinned.hr)) RemoveDirectoryW(migrating.c_str());
    RemoveDirectoryW(route.c_str());
    const auto staging = root / L"staging";
    files::create_directory(staging);
    const auto staged_source = staging / L"item.txt";
    std::ofstream(staged_source) << "item";
    const auto replaced = ops::MigrateWithLink(staged_source.native(), dest.native(), move,
        [](ops::LinkType, std::wstring temporary, std::wstring) -> DWORD {
            std::ofstream(files::path(temporary)) << "unrelated";
            return ERROR_SUCCESS;
        });
    bool preserved = false;
    for (const auto& entry : files::directory_iterator(staging))
        if (entry.path() != staged_source && entry.file_size() == 9) preserved = true;
    check(replaced.hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) && preserved && files::exists(staged_source) &&
        !files::exists(dest / staged_source.filename()), "an unexpected regular file at the temporary path is never removed");
    const auto denied = ops::MigrateWithLink(folder.native(), dest.native(), move,
        [](ops::LinkType, std::wstring, std::wstring) -> DWORD { return ERROR_ACCESS_DENIED; });
    check(denied.hr == E_ACCESSDENIED && !files::exists(moved_folder) && files::exists(folder / L"child" / L"nested.txt"),
        "a simulated link failure rolls the moved tree back to the original path");
    const auto race = root / L"race";
    files::create_directory(race);
    std::ofstream(race / L"original") << "original";
    const auto occupied = ops::MigrateWithLink(race.native(), dest.native(), move,
        [](ops::LinkType, std::wstring source, std::wstring) -> DWORD {
            std::ofstream(files::path(source)) << "new owner";
            return ERROR_ALREADY_EXISTS;
        });
    check(FAILED(occupied.hr) && files::file_size(race) == 9 && files::exists(dest / L"race" / L"original") &&
        occupied.message.find((dest / L"race").native()) != std::wstring::npos,
        "an occupied original path is not overwritten during rollback and the destination is reported");
    check(run(file, dest, true) && matches(file, moved_file) && files::file_size(moved_file) == 6 &&
        !form().ready, "Enter moves a file and leaves a working link without allowing an immediate repeat");
    if (matches(file, moved_file)) std::ofstream(file, std::ios::app) << "!";
    check(files::exists(moved_file) && files::file_size(moved_file) == 7,
        "writes at the original file path reach the migrated file");
    check(run(folder, dest) && matches(folder / L"child" / L"nested.txt", moved_folder / L"child" / L"nested.txt") &&
        (GetFileAttributesW(folder.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT), "mouse moves a tree and leaves a working junction");
    check(!state.ops.CanUndo(), "a plain move undo cannot overwrite the new link");
    const auto cross = files::temp_directory_path() / id;
    if (cross.root_name() != root.root_name() && files::create_directory(cross)) {
        const auto second = root / L"cross";
        files::create_directory(second);
        std::ofstream(second / L"payload") << "cross";
        check(run(second, cross) && matches(second / L"payload", cross / L"cross" / L"payload"),
            "cross-volume folder migration preserves nested content");
        RemoveDirectoryW(second.c_str());
        const auto other = root / L"other.txt";
        std::ofstream(other) << "another";
        const bool ok = run(other, cross);
        check(ok ? matches(other, cross / other.filename()) :
            state.ops.Status().failure_hr == HRESULT_FROM_WIN32(ERROR_PRIVILEGE_NOT_HELD) &&
                files::file_size(other) == 7 && !files::exists(cross / other.filename()),
            "cross-volume file is linked or retained when symbolic links are unavailable");
        files::remove_all(cross);
    }
    state.ops.Stop();
    CloseLinkCreation(state);
    RemoveDirectoryW(folder.c_str());
    for (const auto& entry : files::directory_iterator(root))
        check(!entry.path().filename().native().starts_with(L".pulse-link-"), "no pending link left behind");
    files::remove_all(root);
}
