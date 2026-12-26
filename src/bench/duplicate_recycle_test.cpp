// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../ui/file_operation_dialog.h"
#include "../common/unique_resource.h"
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
namespace files = std::filesystem;
using namespace pulse;
int failures = 0;

void Check(bool value, const char* label) {
    std::cout << (value ? "[PASS] " : "[FAIL] ") << label << std::endl;
    if (!value) ++failures;
}

bool MediumIntegrity() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    alignas(TOKEN_MANDATORY_LABEL) BYTE data[256]{};
    DWORD size{};
    const bool ok = GetTokenInformation(token, TokenIntegrityLevel, data, sizeof(data), &size) != FALSE;
    CloseHandle(token);
    if (!ok) return false;
    auto sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(data)->Label.Sid;
    const DWORD rid = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    std::cout << "Process integrity RID " << rid << std::endl;
    return rid == SECURITY_MANDATORY_MEDIUM_RID;
}

template<typename Predicate>
bool Wait(Predicate ready) {
    const auto end = GetTickCount64() + 30000;
    do {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (ready()) return true;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
    } while (GetTickCount64() < end);
    return false;
}

bool Write(const files::path& path, char data) {
    std::ofstream output(path, std::ios::binary);
    output << std::string(4096, data);
    output.close();
    return output.good();
}

void Exercise(AppState& s, const files::path& root) {
    const auto member = [&](int group, wchar_t name) {
        return root / (std::to_wstring(group) + name + L".bin");
    };
    for (int group = 0; group < 6; ++group)
        for (wchar_t name : std::wstring_view(L"ABC"))
            if (!Write(member(group, name), static_cast<char>('a' + group))) {
                Check(false, "create isolated duplicate groups");
                return;
            }
    auto& session = s.duplicateScan;
    index::ContentSearchRequest request;
    request.generation = ++session.generation;
    request.root = root.wstring();
    request.maximum_hits = 10000;
    request.mode = index::ContentSearchMode::Duplicates;
    session.scanning = true;
    s.duplicateSearch.Start(nullptr, 0, false);
    s.duplicateSearch.SearchAsync(request);
    const auto scanned = Wait([&] {
        index::ContentSearchUpdate update;
        while (s.duplicateSearch.TakeUpdate(update)) session.ApplyUpdate(update.progress, update.hits);
        return session.completed;
    });
    s.duplicateSearch.Stop();
    Check(scanned && session.CanRecycle() && session.groups.size() == 6 && session.ExtraCount() == 12,
        "scan through Pulse.Index and retain six complete groups");
    if (failures) return;
    for (size_t i = 0; i < session.groups.size(); ++i) {
        const auto& set = session.groups[i];
        for (size_t j = 0; j < set.files.size(); ++j)
            if (set.files[j].name.ends_with(L"A.bin")) session.SetKeep(i, j);
    }
    const auto group_of = [&](int group) {
        for (size_t i = 0; i < session.groups.size(); ++i) {
            const auto& set = session.groups[i];
            if (set.files[set.keep_index].name == member(group, L'A').filename().wstring()) return i;
        }
        return SIZE_MAX;
    };
    const auto first = group_of(0);
    Check(first != SIZE_MAX, "select the intended keeper by name");
    if (failures) return;
    auto snapshot = session.PrepareRecycle(first);
    Check(snapshot && !session.PrepareRecycle(), "reject a second submission of pending results");
    session.SetKeep(first, (session.groups[first].keep_index + 1) % 3);
    Check(snapshot && snapshot->revoked, "a changed keeper revokes the queued snapshot");
    snapshot.reset();
    for (size_t j = 0; j < 3; ++j)
        if (session.groups[first].files[j].name == L"0A.bin") session.SetKeep(first, j);

    s.ops.SetUiWindow(s.hwnd);
    // Freeze the actual request in the queue before changing any file.
    RecycleAllDuplicateExtras(s);
    Check(s.ops.HasPendingFileOperations(), "batch is queued before file changes");
    files::rename(member(1, L'A'), root / L"moved.bin");
    const auto replacement = member(2, L'A');
    const auto old = files::last_write_time(replacement);
    files::rename(replacement, root / L"original.bin");
    Check(Write(replacement, 'c'), "replace keeper with equal bytes at same path");
    files::last_write_time(replacement, old);
    const auto modified = member(3, L'B');
    const auto time = files::last_write_time(modified);
    Check(Write(modified, 'z'), "rewrite an extra without changing size");
    files::last_write_time(modified, time);
    const auto locked = CreateFileW(member(4, L'C').c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Check(locked != INVALID_HANDLE_VALUE, "lock the final extra in a group");
    if (locked == INVALID_HANDLE_VALUE) return;
    struct Close { void operator()(HANDLE h) const { CloseHandle(h); } };
    UniqueResource<HANDLE, nullptr, Close> lock(locked);
    s.ops.Start([] {});
    Check(Wait([&] {
        const auto pending = s.ops.PendingDeleteConfirmation();
        if (!pending) return false;
        const auto& plan = pending->plan;
        Check(plan.duplicate_groups == 2 && plan.targets.size() == 4 && plan.duplicate_bytes == 16384 &&
            plan.duplicate_skipped.find(L"1A.bin") != std::wstring::npos &&
            plan.duplicate_skipped.find(L"2A.bin") != std::wstring::npos &&
            plan.duplicate_skipped.find(L"3B.bin") != std::wstring::npos &&
            plan.duplicate_skipped.find(L"4C.bin") != std::wstring::npos,
            "queued batch reports all four specific failures before confirmation");
        s.ops.ResolveDeleteConfirmation(pending->token, false);
        return true;
    }) && Wait([&] { return !s.ops.HasPendingFileOperations(); }) && s.ops.DrainCompletions().empty(),
        "rejecting the filtered batch preserves both valid groups");
    if (failures) return;
    const auto run = [&](int group, bool accept, bool change, size_t skipped) {
        const auto previous = s.ops.Status().completed_ops;
        if (group == 0) RecycleDuplicateGroup(s, group_of(0));
        else RecycleAllDuplicateExtras(s);
        bool confirmed = false;
        const bool done = Wait([&] {
            if (const auto pending = s.ops.PendingDeleteConfirmation(); pending && !confirmed) {
                confirmed = true;
                const auto& plan = pending->plan;
                const auto spec = ui::BuildDeleteConfirmationSpec(*pending);
                const auto expected = std::vector<std::wstring>{member(group, L'B').filename().wstring(),
                    member(group, L'C').filename().wstring()};
                std::vector<std::wstring> names;
                for (const auto& item : plan.targets) names.push_back(files::path(item.path).filename().wstring());
                std::sort(names.begin(), names.end());
                const bool exact = names == expected && plan.duplicate_groups == 1 &&
                    plan.duplicate_bytes == 8192 && spec.rows.size() == 2 && spec.cancel_is_default &&
                    spec.confirm_text == L"移入回收站" && spec.message.find(L"8") != std::wstring::npos &&
                    (skipped ? plan.duplicate_skipped.find(std::to_wstring(skipped)) != std::wstring::npos
                             : plan.duplicate_skipped.empty());
                Check(exact, "confirmation matches the verified group, paths, total bytes and skipped groups");
                const auto keeper = member(group, L'A');
                auto denied = CreateFileW(keeper.c_str(), GENERIC_WRITE | DELETE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
                Check(denied == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION,
                    "keeper is protected throughout confirmation");
                if (denied != INVALID_HANDLE_VALUE) CloseHandle(denied);
                if (change) session.SetKeep(first, (session.groups[first].keep_index + 1) % 3);
                s.ops.ResolveDeleteConfirmation(pending->token, accept && exact);
            }
            return s.ops.Status().completed_ops > previous && !s.ops.HasPendingFileOperations();
        });
        Check(done && confirmed, "deletion finishes through a single confirmation");
        const auto status = s.ops.Status();
        if (!done || !confirmed || (accept && !change && status.phase != ops::OpPhase::Completed))
            std::wcerr << L"phase " << static_cast<int>(status.phase) << L" hr " << status.failure_hr
                << L" error " << status.last_error << L" path " << status.failed_path << std::endl;
        auto completed = s.ops.DrainCompletions();
        if (!accept || change) {
            Check(completed.empty() && files::exists(member(group, L'B')) && files::exists(member(group, L'C')),
                "cancelled or stale selection leaves every copy intact");
            return;
        }
        Check(status.phase == ops::OpPhase::Completed && completed.size() == 1 &&
            completed[0].type == ops::OpType::RecycleDelete && completed[0].sources.size() == 2 &&
            files::exists(member(group, L'A')) && !files::exists(member(group, L'B')) &&
            !files::exists(member(group, L'C')), "only B and C reach the Recycle Bin");
        for (const auto& result : completed) session.RemoveDeleted(result.sources);
    };
    run(0, false, false, 0);
    if (failures) return;
    run(0, true, true, 0);
    if (failures) return;
    for (size_t j = 0; j < 3; ++j)
        if (session.groups[first].files[j].name == L"0A.bin") session.SetKeep(first, j);
    run(0, true, false, 0);
    if (failures) return;
    Check(session.groups.size() == 5, "successful single group removed from the model");

    run(5, true, false, 4);
    lock.reset();
    bool untouched = session.groups.size() == 4;
    for (int group = 1; group <= 4; ++group)
        untouched &= files::exists(member(group, L'B')) && files::exists(member(group, L'C'));
    Check(untouched, "moved, replaced, rewritten and locked groups skipped intact");
    for (int group : {5, 0}) {
        const auto count = s.ops.Status().completed_ops;
        const bool restored = Wait([&] { return s.ops.CanUndo(); }) && s.ops.Undo() &&
            Wait([&] { return s.ops.Status().completed_ops > count; }) &&
            files::exists(member(group, L'B')) && files::exists(member(group, L'C'));
        Check(restored, "undo restores isolated recycled files before cleanup");
        if (!restored) break;
    }
}
} // namespace

int main() {
    if (!MediumIntegrity()) return 2;
    OleInitialize(nullptr);
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    const auto root = files::absolute(L"bench_data/phase1") /
        (L"recycle-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (!files::create_directories(root)) return 2;
    auto state = std::make_unique<pulse::AppState>();
    state->isolatedTest = true;
    state->appPrefs.persist = state->places.persist = state->searchHistory.persist = state->ctxMenuPrefs.persist = false;
    state->hwnd = CreateWindowExW(0, L"STATIC", L"Recycle fixture", WS_OVERLAPPEDWINDOW,
        0, 0, 640, 480, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!state->hwnd) return 2;
    Exercise(*state, root);
    state->ops.Stop();
    DestroyWindow(state->hwnd);
    state->hwnd = nullptr;
    state.reset();
    OleUninitialize();
    if (!failures) files::remove_all(root);
    else std::wcerr << L"Retained fixture " << root << std::endl;
    return failures ? 1 : 0;
}
