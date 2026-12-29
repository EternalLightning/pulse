// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ops/ops_manager.h"
#include "../common/localization.h"
#include "../common/file_operation_error.h"
#include "../fs/fs_recycle.h"
#include "../common/path_utils.h"
#include "../shell_host/deletion_identity.h"
#include "../ops/delete_operation.h"
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <iostream>
#include <thread>
#include <atomic>
#include <commctrl.h>
#include <shlobj.h>
#include <winnetwk.h>
#include <tlhelp32.h>

namespace pulse::ops {
struct DeleteIntegrationProbe {
    static uint32_t LastBackendResult(const OpsManager& manager) { return static_cast<uint32_t>(manager.Status().failure_hr); }
};
}

namespace {
std::vector<DWORD> OwnedShellProcesses() {
    std::vector<DWORD> hosts;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    PROCESSENTRY32W entry{sizeof(entry)};
    if (snapshot != INVALID_HANDLE_VALUE && Process32FirstW(snapshot, &entry)) {
        do {
            if (entry.th32ParentProcessID == GetCurrentProcessId() && _wcsicmp(entry.szExeFile, L"Pulse.Shell.exe") == 0)
                hosts.push_back(entry.th32ProcessID);
        } while (Process32NextW(snapshot, &entry));
    }
    if (snapshot != INVALID_HANDLE_VALUE) CloseHandle(snapshot);
    return hosts;
}

int RunConfirmationIdentity() {
    using namespace pulse;
    const auto parent = std::filesystem::absolute(L"bench_data").lexically_normal();
    const auto root = parent / (L"delete-confirmation-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    const auto source = root / L"selected.txt";
    const auto original = root / L"original.txt";
    std::ofstream(source) << "original";
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse confirmation identity fixture", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ops::OpsManager manager;
    manager.SetUiWindow(owner);
    manager.Start([] {});
    ops::OpRequest request;
    request.type = ops::OpType::RealDelete;
    request.sources = {source.wstring()};
    const auto task = manager.Submit(request);
    const auto deadline = GetTickCount64() + 10000;
    std::optional<ops::DeleteConfirmation> pending;
    while (!(pending = manager.PendingDeleteConfirmation()) && GetTickCount64() < deadline) Sleep(10);
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << '\n';
        if (!ok) ++failures;
    };
    check(task && pending.has_value(), "permanent deletion waits for confirmation");
    if (pending) {
        std::filesystem::rename(source, original);
        std::ofstream(source) << "replacement";
        manager.ResolveDeleteConfirmation(pending->token, true);
        while (manager.HasPendingFileOperations() && GetTickCount64() < deadline) Sleep(10);
        const auto status = manager.Status();
        check(status.task_id == task && status.phase == ops::OpPhase::Failed &&
            status.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID),
            "confirmation refuses a same-name replacement before backend dispatch");
        check(std::filesystem::exists(source) && std::filesystem::exists(original) &&
            manager.DrainCompletions().empty(), "replacement and renamed original both survive rejected deletion");
        const auto second_task = manager.Submit(request);
        const auto second_deadline = GetTickCount64() + 10000;
        pending.reset();
        while (!(pending = manager.PendingDeleteConfirmation()) && GetTickCount64() < second_deadline) Sleep(10);
        check(second_task && pending.has_value(), "a fresh request receives a new confirmation");
        if (pending) {
            manager.ResolveDeleteConfirmation(pending->token, true);
            while (manager.HasPendingFileOperations() && GetTickCount64() < second_deadline) Sleep(10);
            check(manager.Status().phase == ops::OpPhase::Completed && !std::filesystem::exists(source) &&
                std::filesystem::exists(original), "confirmed unchanged identity deletes only its selected fixture");
        }
    }
    manager.Stop();
    DestroyWindow(owner);
    const auto cleanup = std::filesystem::absolute(root).lexically_normal();
    if (cleanup.parent_path() == parent && cleanup.filename() == root.filename())
        std::filesystem::remove_all(cleanup);
    return failures ? 1 : 0;
}

int RunIndexValidation() {
    const auto parent = std::filesystem::absolute(L"bench_data").lexically_normal();
    const auto root = parent / (L"recycle-index-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    const auto index = root / L"$Itest";
    std::ofstream(root / L"$Rtest") << "fixture";
    const auto write = [&](const std::wstring& path, uint32_t declared) {
        std::ofstream stream(index, std::ios::binary | std::ios::trunc);
        const uint64_t version = 2, size = 7, deleted = 0;
        stream.write(reinterpret_cast<const char*>(&version), sizeof(version));
        stream.write(reinterpret_cast<const char*>(&size), sizeof(size));
        stream.write(reinterpret_cast<const char*>(&deleted), sizeof(deleted));
        stream.write(reinterpret_cast<const char*>(&declared), sizeof(declared));
        stream.write(reinterpret_cast<const char*>(path.data()), path.size() * sizeof(wchar_t));
    };
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << '\n';
        if (!ok) ++failures;
    };
    pulse::fs::RecycleItem item;
    std::wstring original = (root / L"original.txt").wstring();
    original.push_back(L'\0');
    write(original, static_cast<uint32_t>(original.size()));
    check(pulse::fs::ReadRecycleIndex(index.wstring(), item) &&
        item.original_path == (root / L"original.txt").wstring(), "valid recycle index preserves exact original path");
    write(original, static_cast<uint32_t>(original.size() + 5));
    check(!pulse::fs::ReadRecycleIndex(index.wstring(), item), "truncated recycle index cannot shorten restore destination");
    original += L"suffix";
    write(original, static_cast<uint32_t>(original.size()));
    check(!pulse::fs::ReadRecycleIndex(index.wstring(), item), "embedded null cannot hide restore path suffix");
    const auto write_v1 = [&](const std::wstring& path) {
        std::ofstream stream(index, std::ios::binary | std::ios::trunc);
        const uint64_t version = 1, size = 7, deleted = 0;
        stream.write(reinterpret_cast<const char*>(&version), sizeof(version));
        stream.write(reinterpret_cast<const char*>(&size), sizeof(size));
        stream.write(reinterpret_cast<const char*>(&deleted), sizeof(deleted));
        stream.write(reinterpret_cast<const char*>(path.data()), path.size() * sizeof(wchar_t));
    };
    original = (root / L"original.txt").wstring();
    const std::wstring terminated = original + std::wstring(1, L'\0');
    write_v1(terminated);
    check(pulse::fs::ReadRecycleIndex(index.wstring(), item) && item.original_path == original,
        "valid v1 recycle index preserves exact original path");
    write_v1(original);
    check(!pulse::fs::ReadRecycleIndex(index.wstring(), item),
        "v1 recycle index without a terminator cannot authorize a restore path");
    write_v1(original.substr(0, original.size() - 3));
    check(!pulse::fs::ReadRecycleIndex(index.wstring(), item),
        "truncated v1 recycle index cannot shorten restore destination");
    const auto cleanup = std::filesystem::absolute(root).lexically_normal();
    if (cleanup.parent_path() == parent && cleanup.filename() == root.filename())
        std::filesystem::remove_all(cleanup);
    return failures ? 1 : 0;
}

std::string Utf8(const std::wstring& text) {
    const int count = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(count, '\0');
    if (count) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), count, nullptr, nullptr);
    return result;
}

int RunPermanentFromBin() {
    using namespace pulse;
    const auto root = std::filesystem::absolute(std::filesystem::path(L"bench_data") /
        (L"recycle-permanent-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    std::filesystem::create_directories(root / L"folder");
    std::ofstream(root / L"item.txt") << "recycled file fixture";
    std::ofstream(root / L"folder/child.txt") << "recycled directory fixture";
    const std::vector<std::wstring> originals = {(root / L"item.txt").wstring(), (root / L"folder").wstring()};
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse isolated recycle deletion test", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ops::OpsManager manager;
    manager.SetUiWindow(owner); manager.Start([] {});
    int failures = 0;
    auto check = [&](bool ok, const char* text) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << text << std::endl;
        failures += !ok;
    };
    auto wait = [&](auto ready) {
        const auto deadline = GetTickCount64() + 15000;
        while (!ready() && GetTickCount64() < deadline) {
            Sleep(5);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        }
        return ready();
    };
    auto exists = [](const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; };
    ops::OpRequest recycle; recycle.type = ops::OpType::RecycleDelete; recycle.sources = originals;
    auto before = manager.Status().completed_ops;
    manager.Submit(recycle);
    const bool recycled = wait([&] { return manager.Status().completed_ops > before; }) &&
        manager.Status().phase == ops::OpPhase::Completed && !exists(originals[0]) && !exists(originals[1]);
    check(recycled, "recycle only the isolated file and nonempty directory");
    manager.DrainCompletions();
    std::vector<fs::DirEntry> entries;
    std::vector<std::wstring> payloads, indexes;
    if (recycled && fs::EnumerateRecycleBinAtRoot(root.root_name().wstring() + L"\\$Recycle.Bin", entries)) {
        for (const auto& original : originals) {
            const auto found = std::find_if(entries.begin(), entries.end(), [&](const auto& entry) {
                return entry.full_path == fs::NormalizePath(original);
            });
            if (found != entries.end()) {
                payloads.push_back(found->recycle_path);
                indexes.push_back(fs::RecycleIndexPath(found->recycle_path));
            }
        }
    }
    check(payloads.size() == originals.size(), "resolve the exact current-user recycle identities for these fixtures");
    if (payloads.size() == originals.size()) {
        ops::OpRequest permanent; permanent.type = ops::OpType::RealDelete; permanent.sources = payloads;
        for (size_t i = 0; i < payloads.size(); ++i)
            permanent.delete_targets.push_back({originals[i], {payloads[i]}, true});
        before = manager.Status().completed_ops; manager.Submit(permanent);
        bool pending = wait([&] { return manager.PendingDeleteConfirmation().has_value(); });
        check(pending, "permanent recycle-item deletion still requires confirmation");
        if (const auto confirmation = manager.PendingDeleteConfirmation()) manager.ResolveDeleteConfirmation(confirmation->token, false);
        check(wait([&] { return manager.Status().completed_ops > before; }) &&
            exists(payloads[0]) && exists(payloads[1]) && exists(indexes[0]) && exists(indexes[1]) &&
            manager.DrainCompletions().empty(), "cancel leaves both recycle payloads and metadata untouched");
        // The display/original path is not the authorized recycle payload.
        std::ofstream(root / L"item.txt") << "live replacement must survive";
        before = manager.Status().completed_ops; manager.Submit(permanent);
        pending = wait([&] { return manager.PendingDeleteConfirmation().has_value(); });
        if (const auto confirmation = manager.PendingDeleteConfirmation()) manager.ResolveDeleteConfirmation(confirmation->token, true);
        const bool done = wait([&] { return manager.Status().completed_ops > before; });
        const bool deleted = pending && done && manager.Status().phase == ops::OpPhase::Completed &&
            !exists(payloads[0]) && !exists(payloads[1]) && !exists(indexes[0]) && !exists(indexes[1]);
        check(deleted, "confirmed deletion removes the exact recycle file, nonempty directory and both metadata records");
        const auto completions = manager.DrainCompletions();
        check(deleted && completions.size() == 1 && completions[0].type == ops::OpType::RealDelete &&
            completions[0].sources == originals,
            "successful completion reports the logical recycle entries for UI removal");
        std::ifstream replacement(root / L"item.txt");
        std::string text; std::getline(replacement, text); replacement.close();
        check(text == "live replacement must survive", "same-name live file at the original location is preserved");
        if (!deleted) {
            std::cout << "[INFO] backend HRESULT=0x" << std::hex << ops::DeleteIntegrationProbe::LastBackendResult(manager) << std::dec << std::endl;
            std::cout << "[INFO] " << Utf8(manager.Status().last_error) << std::endl;
            const HRESULT initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            for (const auto& path : {payloads[0], indexes[0]}) {
                IShellItem* item = nullptr;
                const auto parsing_path = pulse::path::StripExtendedPathPrefix(path);
                HRESULT hr = SHCreateItemFromParsingName(parsing_path.c_str(), nullptr, IID_PPV_ARGS(&item));
                PWSTR parsed = nullptr;
                if (SUCCEEDED(hr)) hr = item->GetDisplayName(SIGDN_FILESYSPATH, &parsed);
                std::cout << "[INFO] Shell path hr=0x" << std::hex << static_cast<uint32_t>(hr) << std::dec
                    << " requested=" << Utf8(path) << " resolved=" << Utf8(parsed ? parsed : L"") << std::endl;
                if (parsed) CoTaskMemFree(parsed);
                if (item) item->Release();
            }
            if (SUCCEEDED(initialized)) CoUninitialize();
            std::filesystem::remove(root / L"item.txt");
            before = manager.Status().completed_ops;
            manager.Undo();
            check(wait([&] { return manager.Status().completed_ops > before; }) &&
                exists(originals[0]) && exists(originals[1]), "restore the isolated fixtures after a failed backend check");
        }
    }
    manager.Stop(); if (owner) DestroyWindow(owner);
    if (failures == 0) {
        std::filesystem::remove(root / L"item.txt");
        std::filesystem::remove(root);
    }
    return failures ? 1 : 0;
}

DWORD deletion_identity_query_error = ERROR_INVALID_PARAMETER;
BOOL WINAPI DeletionIdentityQuery(HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID, DWORD) {
    SetLastError(deletion_identity_query_error);
    return FALSE;
}
BOOL WINAPI EmptyDeletionIdentityQuery(HANDLE, FILE_INFO_BY_HANDLE_CLASS, LPVOID data, DWORD size) {
    ZeroMemory(data, size);
    return TRUE;
}

int RunDeletionIdentity() {
    using pulse::shell::IsSameDeletionItem;
    const auto root = std::filesystem::absolute(std::filesystem::path(L"bench_data") /
        (L"deletion-identity-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    std::filesystem::create_directories(root / L"sensitive");
    std::ofstream(root / L"item.txt") << "identity fixture";
    std::ofstream(root / L"other.txt") << "different identity";
    int failures = 0;
    auto check = [&](bool ok, const char* text) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << text << std::endl;
        failures += !ok;
    };
    const auto file = (root / L"item.txt").wstring();
    check(IsSameDeletionItem(L"\\\\?\\" + file, file), "extended prefix preserves the exact authorized path");
    check(IsSameDeletionItem(file, (root / L"ITEM.TXT").wstring()), "casing change resolves to the same file identity");
    for (const DWORD unsupported : {ERROR_INVALID_PARAMETER, ERROR_NOT_SUPPORTED,
            ERROR_INVALID_FUNCTION, ERROR_CALL_NOT_IMPLEMENTED}) {
        deletion_identity_query_error = unsupported;
        check(IsSameDeletionItem(file, (root / L"ITEM.TXT").wstring(), DeletionIdentityQuery),
            "legacy-only provider accepts Shell casing normalization after identity validation");
    }
    deletion_identity_query_error = ERROR_ACCESS_DENIED;
    check(!IsSameDeletionItem(file, (root / L"ITEM.TXT").wstring(), DeletionIdentityQuery),
        "identity access denial is never bypassed with a legacy query");
    check(!IsSameDeletionItem(file, (root / L"ITEM.TXT").wstring(), EmptyDeletionIdentityQuery),
        "an empty provider file ID cannot authorize a casing change");
    deletion_identity_query_error = ERROR_NOT_SUPPORTED;
    check(!IsSameDeletionItem(file, (root / L"other.txt").wstring()), "different path is rejected");
    check(!IsSameDeletionItem((root / L"missing.txt").wstring(), (root / L"MISSING.TXT").wstring()),
        "unverifiable casing change is rejected");
    const auto sensitive = (root / L"sensitive").wstring();
    const HANDLE directory = CreateFileW(sensitive.c_str(), FILE_WRITE_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    FILE_CASE_SENSITIVE_INFO info{FILE_CS_FLAG_CASE_SENSITIVE_DIR};
    const bool enabled = directory != INVALID_HANDLE_VALUE &&
        SetFileInformationByHandle(directory, FileCaseSensitiveInfo, &info, sizeof(info));
    const DWORD error = enabled ? ERROR_SUCCESS : GetLastError();
    if (directory != INVALID_HANDLE_VALUE) CloseHandle(directory);
    if (enabled) {
        const auto lower = (root / L"sensitive/case.txt").wstring();
        const auto upper = (root / L"sensitive/CASE.TXT").wstring();
        std::ofstream(lower) << "lower identity";
        std::ofstream(upper) << "upper identity";
        check(!IsSameDeletionItem(lower, upper), "distinct case-sensitive files cannot authorize each other");
        check(!IsSameDeletionItem(lower, upper, DeletionIdentityQuery),
            "legacy file identity rejects distinct case-sensitive files");
        check(IsSameDeletionItem(lower, lower), "exact case-sensitive file remains authorized");
    } else {
        std::cout << "[SKIP] case-sensitive directory unavailable, Win32 error=" << error << std::endl;
    }
    std::filesystem::remove_all(root);
    return failures ? 1 : 0;
}

int RunNetworkRootDeletion(std::wstring drive_root) {
    using namespace pulse;
    if (drive_root.size() == 2 && drive_root[1] == L':') drive_root += L'\\';
    if (drive_root.size() != 3 || drive_root[1] != L':' || drive_root[2] != L'\\' ||
        GetDriveTypeW(drive_root.c_str()) != DRIVE_REMOTE) {
        std::cerr << "[FAIL] --network-root requires a mapped remote drive root\n";
        return 1;
    }
    const auto root = drive_root + L".pulse-delete-fixture-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64());
    // CREATE_NEW/CreateDirectory isolate all mutation from pre-existing items.
    if (!CreateDirectoryW(root.c_str(), nullptr)) {
        std::cout << "[FAIL] fixture directory creation, Win32=" << GetLastError() << '\n';
        return 1;
    }
    const auto selected = root + L"\\selected.txt", original = root + L"\\original.txt";
    const auto folder = root + L"\\folder", child = folder + L"\\child.txt";
    const auto create = [](const std::wstring& path) {
        const HANDLE output = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (output == INVALID_HANDLE_VALUE) return false;
        const char data[] = "Pulse isolated network deletion fixture";
        DWORD written = 0;
        const bool ok = WriteFile(output, data, sizeof(data), &written, nullptr) && written == sizeof(data);
        CloseHandle(output);
        return ok;
    };
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << std::endl;
        failures += !ok;
    };
    const auto exists = [](const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; };
    const bool created = CreateDirectoryW(folder.c_str(), nullptr) && create(selected) && create(child);
    check(created, "create only uniquely named remote file and directory fixtures");
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse mapped-drive deletion fixture", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ops::OpsManager manager;
    manager.SetUiWindow(owner);
    manager.Start([] {});
    const auto wait = [&](auto ready) {
        const auto deadline = GetTickCount64() + 60000;
        while (!ready() && GetTickCount64() < deadline) {
            Sleep(10);
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        return ready();
    };
    if (created && owner) {
        ops::OpRequest request;
        request.type = ops::OpType::RecycleDelete;
        request.sources = {selected, folder};
        const auto task = manager.Submit(request);
        std::optional<ops::DeleteConfirmation> pending;
        bool awaiting = task && wait([&] {
            pending = manager.PendingDeleteConfirmation();
            return pending.has_value() || !manager.HasPendingFileOperations();
        }) && pending.has_value();
        check(awaiting && pending->plan.targets.size() == 2 &&
            std::all_of(pending->plan.targets.begin(), pending->plan.targets.end(), [](const auto& target) {
                return target.disposition == ops::DeleteDisposition::Permanent;
            }), "mapped-drive deletion requests explicit permanent confirmation");
        if (awaiting) {
            manager.ResolveDeleteConfirmation(pending->token, false);
            check(wait([&] { return !manager.HasPendingFileOperations(); }) &&
                manager.Status().phase == ops::OpPhase::Cancelled && exists(selected) &&
                exists(child) && manager.DrainCompletions().empty() && !manager.CanUndo(),
                "cancelling mapped-drive deletion preserves the selected file and directory without success evidence");
            pending.reset();
            const auto retry_task = manager.Submit(request);
            awaiting = retry_task && wait([&] {
                pending = manager.PendingDeleteConfirmation();
                return pending.has_value() || !manager.HasPendingFileOperations();
            }) && pending.has_value();
            check(awaiting, "a cancelled mapped-drive deletion can be submitted for fresh confirmation");
        }
        if (awaiting) {
            const bool replaced = MoveFileW(selected.c_str(), original.c_str()) && create(selected);
            check(replaced, "replace the selected fixture while confirmation is pending");
            manager.ResolveDeleteConfirmation(pending->token, replaced);
            check(wait([&] { return !manager.HasPendingFileOperations(); }) &&
                manager.Status().phase == ops::OpPhase::Failed &&
                manager.Status().failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) &&
                exists(selected) && exists(original) && exists(child) && manager.DrainCompletions().empty(),
                "remote same-name replacement is refused and the entire batch survives");
            if (replaced) {
                request.sources = {selected, original, folder};
                const auto fresh_task = manager.Submit(request);
                pending.reset();
                const bool fresh_awaiting = fresh_task && wait([&] {
                    pending = manager.PendingDeleteConfirmation();
                    return pending.has_value() || !manager.HasPendingFileOperations();
                }) && pending.has_value();
                check(fresh_awaiting, "a fresh remote deletion captures the current live identities");
                if (fresh_awaiting) {
                    manager.ResolveDeleteConfirmation(pending->token, true);
                    const bool completed = wait([&] { return !manager.HasPendingFileOperations(); });
                    check(completed && manager.Status().phase == ops::OpPhase::Completed &&
                        !manager.Status().elevation_retry_available && !manager.CanUndo(),
                        "confirmed remote file and directory deletion completes without an elevation retry");
                    if (!completed || manager.Status().phase != ops::OpPhase::Completed) {
                        std::cout << "[INFO] hr=0x" << std::hex << manager.Status().failure_hr << std::dec << '\n';
                        std::cout << "[INFO] " << Utf8(manager.Status().last_error) << std::endl;
                    }
                }
            }
        }
    }
    manager.CancelCurrent();
    manager.Stop();
    if (owner) DestroyWindow(owner);
    check(!exists(selected) && !exists(original) && !exists(folder), "Shell deleted every confirmed remote physical root");
    // Explicit owned paths only: never recursively clean a user-supplied root.
    for (const auto& path : {selected, original, child}) if (exists(path)) DeleteFileW(path.c_str());
    if (exists(folder)) RemoveDirectoryW(folder.c_str());
    check(RemoveDirectoryW(root.c_str()) != FALSE, "remove the uniquely created remote fixture directory");
    return failures ? 1 : 0;
}

int RunRemovableDeletePlan(std::wstring root) {
    using namespace pulse;
    if (root.size() == 2 && root[1] == L':') root += L'\\';
    if (root.size() != 3 || root[1] != L':' || root[2] != L'\\' ||
        GetDriveTypeW(root.c_str()) != DRIVE_REMOVABLE) {
        std::cerr << "[FAIL] --removable-plan requires a removable drive root with an unavailable Recycle Bin\n";
        return 1;
    }
    ops::OpRequest request;
    request.type = ops::OpType::RecycleDelete;
    request.sources = {root + L".pulse-plan-only.txt",
        std::filesystem::absolute(L"bench_data/.pulse-plan-only.txt").wstring()};
    std::wstring error;
    auto plan = ops::BuildDeletePlan(request, 1, error);
    const bool mixed = error.empty() && plan.targets.size() == 2 &&
        plan.targets[0].disposition == ops::DeleteDisposition::Permanent &&
        plan.targets[0].reason == l10n::Get(l10n::StringId::DeleteReasonRemovable) &&
        !plan.targets[0].reason.empty() &&
        plan.targets[1].disposition == ops::DeleteDisposition::RecycleRequested;
    ops::DeleteService service;
    const auto decision = service.Prepare(std::move(plan));
    const bool rejected = decision.decision == ops::DeleteDecision::AwaitingConfirmation &&
        service.Resolve(decision.token, false) && !service.TakeAccepted(decision.token);
    std::cout << (mixed && rejected ? "[PASS] " : "[FAIL] ")
              << "unavailable removable recycle requests confirmation while preserving local recycle intent\n";
    return mixed && rejected ? 0 : 1;
}

int RunNetworkDeletion() {
    using namespace pulse;
    const auto root = std::filesystem::absolute(std::filesystem::path(L"bench_data") /
        (L"network-delete-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    std::filesystem::create_directories(root);
    const auto local = (root / L"local.txt").wstring();
    const auto network_file = (root / (L"network-fixture-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()) + L".txt")).wstring();
    std::ofstream(local) << "recycle this local file";
    std::ofstream(network_file) << "delete only this isolated network fixture";
    const auto unc = L"\\\\localhost\\" + network_file.substr(0, 1) + L"$" + network_file.substr(2);
    int failures = 0;
    auto check = [&](bool ok, const char* text) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << text << std::endl;
        failures += !ok;
    };
    ops::OpRequest request; request.type = ops::OpType::RecycleDelete;
    request.sources = {local, unc};
    std::wstring error;
    const auto plan = ops::BuildDeletePlan(request, 1, error);
    check(error.empty() && plan.targets.size() == 2 &&
        plan.targets[0].disposition == ops::DeleteDisposition::RecycleRequested &&
        plan.targets[1].disposition == ops::DeleteDisposition::Permanent && !plan.targets[1].reason.empty(),
        "UNC permanent confirmation retains local recycling intent in a mixed batch");
    if (!error.empty() || plan.targets.size() != 2 || plan.targets[1].reason.empty())
        std::cout << "[INFO] preparation error=" << Utf8(error) << " targets=" << plan.targets.size()
            << " network reason=" << Utf8(l10n::Get(l10n::StringId::DeleteReasonNetwork)) << std::endl;
    if (GetFileAttributesW(unc.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::cout << "[SKIP] localhost share unavailable, Win32 error=" << GetLastError() << std::endl;
        std::filesystem::remove_all(root); return failures ? 1 : 0;
    }
    wchar_t drive[] = {0, L':', 0};
    const DWORD drives = GetLogicalDrives();
    for (wchar_t letter = L'W'; letter >= L'G'; --letter)
        if ((drives & (1u << (letter - L'A'))) == 0) { drive[0] = letter; break; }
    const auto remote = L"\\\\localhost\\" + root.root_name().wstring().substr(0, 1) + L"$";
    NETRESOURCEW resource{}; resource.dwType = RESOURCETYPE_DISK;
    resource.lpLocalName = drive; resource.lpRemoteName = const_cast<wchar_t*>(remote.c_str());
    const DWORD connected = drive[0] ? WNetAddConnection2W(&resource, nullptr, nullptr, CONNECT_TEMPORARY) : ERROR_NO_MORE_ITEMS;
    if (connected == NO_ERROR) {
        request.sources = {std::wstring(drive) + network_file.substr(2)};
        const auto mapped = ops::BuildDeletePlan(request, 3, error);
        check(error.empty() && mapped.targets.size() == 1 && mapped.targets[0].disposition == ops::DeleteDisposition::Permanent,
            "temporary mapped share uses Pulse permanent confirmation");
    } else std::cout << "[SKIP] temporary drive mapping unavailable, Win32 error=" << connected << std::endl;
    request.sources = {local, connected == NO_ERROR ? std::wstring(drive) + network_file.substr(2) : unc};
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse network deletion fixture", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ops::OpsManager manager; manager.SetUiWindow(owner); manager.Start([] {});
    auto wait = [&](auto ready) {
        const auto deadline = GetTickCount64() + 15000;
        while (!ready() && GetTickCount64() < deadline) { Sleep(5); MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        }
        return ready();
    };
    std::atomic<bool> stop{false}, native_warning{false};
    std::thread observer([&] {
        while (!stop.load()) {
            const auto hosts = OwnedShellProcesses();
            struct Context { const std::wstring& leaf; std::atomic<bool>& warned; const std::vector<DWORD>& hosts; } context{network_file, native_warning, hosts};
            EnumWindows([](HWND window, LPARAM param) -> BOOL {
                if (!IsWindowVisible(window)) return TRUE;
                DWORD pid = 0; GetWindowThreadProcessId(window, &pid);
                auto& value = *reinterpret_cast<Context*>(param);
                if (std::find(value.hosts.begin(), value.hosts.end(), pid) == value.hosts.end()) return TRUE;
                std::wstring text;
                EnumChildWindows(window, [](HWND child, LPARAM result) -> BOOL {
                    wchar_t label[2048]{}; GetWindowTextW(child, label, ARRAYSIZE(label));
                    *reinterpret_cast<std::wstring*>(result) += label; return TRUE;
                }, reinterpret_cast<LPARAM>(&text));
                if (text.find(std::filesystem::path(value.leaf).filename().wstring()) != std::wstring::npos &&
                    (text.find(L"永久") != std::wstring::npos || text.find(L"permanent") != std::wstring::npos)) {
                    value.warned.store(true);
                    PostMessageW(window, WM_CLOSE, 0, 0); // Fail closed if native UI regresses.
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&context));
            Sleep(10);
        }
    });
    auto before = manager.Status().completed_ops; manager.Submit(request);
    check(wait([&] { return manager.PendingDeleteConfirmation().has_value(); }) &&
        manager.Status().phase == ops::OpPhase::WaitingForDeleteConfirmation,
        "Pulse confirmation precedes backend progress or mutation");
    if (const auto confirmation = manager.PendingDeleteConfirmation()) manager.ResolveDeleteConfirmation(confirmation->token, false);
    check(wait([&] { return manager.Status().completed_ops > before; }) &&
        manager.Status().phase == ops::OpPhase::Cancelled && std::filesystem::exists(local) &&
        std::filesystem::exists(network_file) && manager.DrainCompletions().empty(),
        "rejecting mixed network confirmation preserves every selected file");
    before = manager.Status().completed_ops; manager.Submit(request);
    const bool pending = wait([&] { return manager.PendingDeleteConfirmation().has_value(); });
    if (const auto confirmation = manager.PendingDeleteConfirmation()) manager.ResolveDeleteConfirmation(confirmation->token, true);
    const bool done = pending && wait([&] { return manager.Status().completed_ops > before; });
    check(done && manager.Status().phase == ops::OpPhase::Completed &&
        !std::filesystem::exists(local) && !std::filesystem::exists(network_file),
        "acceptance permanently deletes network fixture and recycles local fixture");
    const auto results = manager.DrainCompletions();
    check(results.size() == 2 && results[0].type == ops::OpType::RealDelete &&
        results[0].sources == std::vector<std::wstring>{request.sources[1]} &&
        results[1].type == ops::OpType::RecycleDelete && results[1].sources == std::vector<std::wstring>{local},
        "mixed completion preserves separate permanent and recycle outcomes");
    if (!done || manager.Status().phase != ops::OpPhase::Completed)
        std::cout << "[INFO] " << Utf8(manager.Status().last_error) << std::endl;
    if (manager.CanUndo()) {
        before = manager.Status().completed_ops; manager.Undo();
        check(wait([&] { return manager.Status().completed_ops > before; }) &&
            std::filesystem::exists(local) && !std::filesystem::exists(network_file),
            "Undo restores only local recycle member, never claims network recovery");
    } else check(false, "local recycle member remains undoable");
    stop.store(true); observer.join();
    check(!native_warning.load(), "no Windows permanent-delete dialog appeared during the network operation");
    manager.Stop(); if (owner) DestroyWindow(owner);
    if (connected == NO_ERROR) check(WNetCancelConnection2W(drive, 0, FALSE) == NO_ERROR, "remove only the temporary test drive mapping");
    if (!failures) std::filesystem::remove_all(root);
    return failures ? 1 : 0;
}
}

namespace {
int RunLockedError() {
    using namespace pulse;
    HANDLE token = nullptr;
    DWORD bytes = 0;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        GetTokenInformation(token, TokenIntegrityLevel, nullptr, 0, &bytes);
        std::vector<BYTE> buffer(bytes);
        if (bytes && GetTokenInformation(token, TokenIntegrityLevel, buffer.data(), bytes, &bytes)) {
            const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(buffer.data());
            const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
            std::cout << "[INFO] process integrity RID=" << *GetSidSubAuthority(label->Label.Sid, count - 1) << std::endl;
        }
        CloseHandle(token);
    }
    int failures = 0;
    const auto check = [&](bool value, const char* label) {
        std::cout << (value ? "[PASS] " : "[FAIL] ") << label << std::endl;
        failures += !value;
    };
    const auto parent = std::filesystem::absolute(L"bench_data");
    const auto root = parent / (L"recycle-locked-error-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    std::filesystem::create_directories(root);
    const auto file = root / L"occupied.txt";
    std::ofstream(file) << "isolated sharing-violation fixture";
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (held == INVALID_HANDLE_VALUE) { check(false, "hold dedicated file without delete sharing"); return 1; }
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse isolated occupied-file test", 0,
        0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ops::OpsManager manager;
    manager.SetUiWindow(owner); manager.Start([] {});
    ops::OpRequest request;
    request.type = ops::OpType::RecycleDelete; request.sources = {file.wstring()};
    const auto wait = [&](auto ready) {
        const auto deadline = GetTickCount64() + 20000;
        while (GetTickCount64() < deadline) {
            if (ready()) return true;
            Sleep(5);
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        return ready();
    };
    const auto completed_before = manager.Status().completed_ops;
    manager.Submit(request);
    wait([&] { return manager.Status().completed_ops > completed_before; });
    const auto status = manager.Status();
    check(status.completed_ops > completed_before && status.phase == ops::OpPhase::Failed,
        "production recycle backend reports failure for occupied file");
    check(status.source_label == file.wstring() && status.failed_path == file.wstring(),
        "delete lifecycle retains exact source and failed endpoint paths");
    check(status.failure_hr == COPYENGINE_E_SHARING_VIOLATION_SRC ||
        status.failure_hr == HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION), "failure is a real sharing violation");
    // The Shell host inherits the requested Pulse UI language, which can differ from Windows.
    const auto expected = format::FileOperationErrorText(status.failure_hr, GetThreadUILanguage());
    check(expected.size() > 20 && status.last_error.find(expected) != std::wstring::npos,
        "Shell IPC carries readable reason and original hexadecimal HRESULT");
    check(std::filesystem::exists(file) && manager.DrainCompletions().empty(),
        "failed recycle neither deletes fixture nor publishes a successful completion");
    std::cout << "[INFO] " << Utf8(status.last_error) << std::endl;
    if (!failures) {
        for (int i = 1; i <= 12; ++i) {
            const auto sibling = root / (L"occupied (" + std::to_wstring(i) + L").txt");
            std::ofstream(sibling) << i;
            request.sources.push_back(sibling.wstring());
        }
        manager.Submit(request);
        const bool started = wait([&] {
            const auto active = manager.Status();
            return (active.phase == ops::OpPhase::Running && active.current_item == file.wstring()) ||
                active.completed_ops > status.completed_ops;
        });
        Sleep(75);
        CloseHandle(held);
        held = nullptr;
        const bool finished = wait([&] { return manager.Status().completed_ops > status.completed_ops; });
        const auto after = manager.Status();
        if (after.phase != ops::OpPhase::Completed || !std::filesystem::is_empty(root))
            std::cout << "[INFO] batch: " << Utf8(after.last_error) << ", completed " << after.completed_items
                      << ", original present " << std::filesystem::exists(file) << std::endl;
        check(started && finished && after.phase == ops::OpPhase::Completed &&
            std::filesystem::is_empty(root), "brief sharing conflict resolves within a similar-name batch");
        if (finished && manager.CanUndo()) {
            manager.Undo();
            const bool restored = wait([&] { return manager.Status().completed_ops > after.completed_ops; });
            bool exact = restored && manager.Status().phase == ops::OpPhase::Completed;
            for (size_t i = 0; i < request.sources.size(); ++i) {
                std::string content;
                std::ifstream input(std::filesystem::path{request.sources[i]});
                std::getline(input, content);
                exact &= content == (i ? std::to_string(i) : "isolated sharing-violation fixture");
            }
            check(exact, "one Undo restores every original name and content");
        } else check(false, "batch with transient lock remains undoable");
    }
    manager.Stop(); DestroyWindow(owner);
    if (held) CloseHandle(held);
    const auto cleanup = std::filesystem::absolute(root).lexically_normal();
    if (cleanup.parent_path() == parent && cleanup.filename() == root.filename()) std::filesystem::remove_all(cleanup);
    return failures ? 1 : 0;
}
}

int RunUncConfirmation(bool accept) {
    using namespace pulse;
    namespace fs = std::filesystem;
    const auto parent = fs::absolute(L"bench_data");
    std::error_code error;
    fs::create_directories(parent, error);
    const auto root = parent / (L"unc-confirmation-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    if (error || !CreateDirectoryW(root.c_str(), nullptr)) return 2;
    const auto file = root / L"owned.txt";
    { std::ofstream output(file, std::ios::binary); output << "only this newly created UNC fixture";
      if (!output.good()) return 2; }
    const auto local = file.wstring();
    const auto unc = L"\\\\localhost\\" + local.substr(0, 1) + L"$" + local.substr(2);
    if (GetFileAttributesW(unc.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::cout << "[SKIP] localhost share unavailable; Win32 error=" << GetLastError() << "; no deletion submitted\n";
        DeleteFileW(file.c_str()); RemoveDirectoryW(root.c_str());
        return 77;
    }
    int failures = 0;
    const auto check = [&](bool ok, const char* text) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << text << std::endl;
        failures += !ok;
    };
    HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse owned UNC confirmation", 0, 0, 0, 0, 0,
        HWND_MESSAGE, nullptr, nullptr, nullptr);
    check(owner != nullptr, "create the owned UNC confirmation window");
    if (!owner) return 1;
    ops::OpsManager manager;
    manager.SetUiWindow(owner); manager.Start([] {});
    const auto wait = [&](const auto& ready) {
        const auto deadline = GetTickCount64() + 15000;
        do {
            if (ready()) return true;
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
            Sleep(5);
        } while (GetTickCount64() < deadline);
        return ready();
    };
    ops::OpRequest request; request.type = ops::OpType::RecycleDelete; request.sources = {unc};
    const uint64_t task = manager.Submit(request);
    const bool awaiting = task && wait([&] { return manager.PendingDeleteConfirmation().has_value() || !manager.HasPendingFileOperations(); });
    const auto pending = manager.PendingDeleteConfirmation();
    const bool exact_plan = awaiting && pending && pending->token && pending->plan.task_id == task &&
        pending->plan.targets.size() == 1 && pending->plan.targets[0].path == unc &&
        pending->plan.targets[0].physical_paths == std::vector<std::wstring>{unc} &&
        pending->plan.targets[0].disposition == ops::DeleteDisposition::Permanent && fs::exists(file) &&
        manager.Status().phase == ops::OpPhase::WaitingForDeleteConfirmation;
    check(exact_plan, "Pulse confirms the exact task, token and newly created UNC path before mutation");
    bool resolved = false;
    if (exact_plan) {
        manager.ResolveDeleteConfirmation(pending->token + 1, accept);
        const auto unchanged = manager.PendingDeleteConfirmation();
        check(unchanged && unchanged->token == pending->token && fs::exists(file) &&
            manager.Status().phase == ops::OpPhase::WaitingForDeleteConfirmation,
            "a stale UNC confirmation token leaves the owned request pending");
        manager.ResolveDeleteConfirmation(pending->token, accept);
        resolved = true;
    } else manager.CancelCurrent();
    const bool finished = wait([&] { const auto status = manager.Status(); return status.task_id == task && !status.active &&
        (status.phase == ops::OpPhase::Completed || status.phase == ops::OpPhase::Cancelled || status.phase == ops::OpPhase::Failed); });
    const auto status = manager.Status();
    const auto completed = manager.DrainCompletions();
    if (accept) check(resolved && finished && status.phase == ops::OpPhase::Completed && !fs::exists(file) &&
        completed.size() == 1 && completed[0].task_id == task && completed[0].type == ops::OpType::RealDelete &&
        completed[0].sources == std::vector<std::wstring>{unc} && !manager.CanUndo(),
        "accepting the owned Pulse token records permanent deletion without recycle Undo");
    else check(resolved && finished && status.phase == ops::OpPhase::Cancelled && fs::exists(file) && completed.empty() && !manager.CanUndo(),
        "rejecting the owned Pulse token preserves the file without completion or Undo");
    if (failures) std::wcerr << L"[DIAG] task=" << task << L" HRESULT=" << status.failure_hr << L" " << status.last_error << L" fixture=" << root << std::endl;
    manager.CancelCurrent(); manager.Stop(); DestroyWindow(owner);
    if (!failures) {
        if (fs::exists(file)) check(DeleteFileW(file.c_str()) != FALSE, "remove only the owned cancelled UNC leaf");
        check(RemoveDirectoryW(root.c_str()) != FALSE, "remove only the newly created UNC fixture directory");
    }
    return failures ? 1 : 0;
}

int main(int argc, char** argv) {
    using namespace pulse;
    l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
    if (argc == 3 && std::string_view(argv[1]) == "--network-root") {
        const std::string argument(argv[2]);
        return RunNetworkRootDeletion(std::wstring(argument.begin(), argument.end()));
    }
    if (argc == 3 && std::string_view(argv[1]) == "--removable-plan") {
        const std::string argument(argv[2]);
        return RunRemovableDeletePlan(std::wstring(argument.begin(), argument.end()));
    }
    if (argc == 2 && std::string_view(argv[1]) == "--confirmation-identity") return RunConfirmationIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--index-validation") return RunIndexValidation();
    if (argc == 2 && std::string_view(argv[1]) == "--locked-error") return RunLockedError();
    if (argc == 2 && std::string_view(argv[1]) == "--permanent-from-bin") return RunPermanentFromBin();
    if (argc == 2 && std::string_view(argv[1]) == "--identity-only") return RunDeletionIdentity();
    if (argc == 2 && std::string_view(argv[1]) == "--network-delete") return RunNetworkDeletion();
    if (argc == 2 && std::string_view(argv[1]) == "--unc-warning-accept") return RunUncConfirmation(true);
    if (argc == 2 && std::string_view(argv[1]) == "--unc-warning-cancel") return RunUncConfirmation(false);
    wchar_t module[32768]{};
    if (!GetModuleFileNameW(nullptr, module, ARRAYSIZE(module))) return 2;
    const auto root = std::filesystem::path(module).parent_path().parent_path() /
        L"bench_data/review-changes/recycle-feedback-fixture";
    const auto file = (root / L"recycle-me.txt").lexically_normal().wstring();
    if (GetFileAttributesW(file.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::cout << "[FAIL] dedicated recycle input missing; no operation submitted\n"; return 2;
    }
    const HWND owner = CreateWindowExW(0, L"STATIC", L"Pulse recycle fixture", WS_OVERLAPPEDWINDOW,
        0, 0, 600, 300, nullptr, nullptr, nullptr, nullptr);
    ops::OpsManager manager;
    manager.SetUiWindow(owner); manager.Start([] {});
    int failed = 0;
    auto check = [&](bool ok, const char* text) {
        std::cout << (ok ? "[PASS] " : "[FAIL] ") << text << std::endl;
        failed += !ok;
    };
    auto wait = [&](uint64_t previous) {
        const auto deadline = GetTickCount64() + 30000;
        while (manager.Status().completed_ops == previous && GetTickCount64() < deadline) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT);
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        return manager.Status().completed_ops == previous + 1;
    };
    ops::OpRequest request;
    request.type = ops::OpType::RecycleDelete; request.sources = {file};
    auto previous = manager.Status().completed_ops;
    manager.Submit(request);
    const bool finished = wait(previous);
    const auto completed = manager.DrainCompletions();
    const bool recycled = finished && manager.Status().phase == ops::OpPhase::Completed && completed.size() == 1 &&
        completed[0].type == ops::OpType::RecycleDelete && completed[0].sources == std::vector<std::wstring>{file};
    check(recycled && !manager.PendingDeleteConfirmation() && manager.CanUndo(),
        "ordinary Delete really recycles and offers Undo without Pulse permanent confirmation");
    if (recycled) {
        previous = manager.Status().completed_ops;
        manager.Undo();
        check(wait(previous) && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES &&
            manager.Status().phase == ops::OpPhase::Completed && !manager.CanUndo(),
            "Undo restores exactly the dedicated recycled file");
    } else {
        std::wcerr << L"[INFO] " << manager.Status().last_error << std::endl;
        manager.CancelCurrent();
    }
    if (recycled && failed == 0) {
        // Deliberately retain an older generation in the bin while recycling
        // a newer file at the same path; Undo must use its exact $R identity.
        previous = manager.Status().completed_ops;
        manager.Submit(request);
        const bool old_done = wait(previous);
        const auto old_undo = manager.UndoToJson();
        check(old_done && manager.Status().phase == ops::OpPhase::Completed, "first same-path generation is recycled");
        manager.DrainCompletions();
        const std::string newer = "new generation must be restored, never the older bin item";
        const HANDLE output = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD written = 0;
        const bool created = output != INVALID_HANDLE_VALUE && WriteFile(output, newer.data(), static_cast<DWORD>(newer.size()), &written, nullptr) && written == newer.size();
        if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
        check(created, "create dedicated newer generation at the same original path");
        if (created) {
            previous = manager.Status().completed_ops; manager.Submit(request);
            const bool newer_done = wait(previous);
            check(newer_done && manager.Status().phase == ops::OpPhase::Completed, "newer same-path generation is recycled");
            manager.DrainCompletions();
            previous = manager.Status().completed_ops; manager.Undo();
            const bool restored = wait(previous);
            const HANDLE input = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            char content[128]{}; DWORD read = 0;
            const bool have_content = input != INVALID_HANDLE_VALUE && ReadFile(input, content, sizeof(content), &read, nullptr);
            if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
            check(restored && have_content && std::string(content, read) == newer,
                "Undo selects the exact latest recycled identity despite older same-path bin content");
            manager.DrainCompletions();
            // Keep the newer restored fixture, remove it from this path by a
            // non-destructive rename, then restore the older generation too.
            const auto saved = (root / (L"newer-restored-" + std::to_wstring(GetCurrentProcessId()) + L".txt")).wstring();
            check(MoveFileW(file.c_str(), saved.c_str()) != FALSE, "retain newer restored fixture without deletion");
            check(manager.UndoFromJson(old_undo), "reimport preserved first generation exact Undo");
            previous = manager.Status().completed_ops; manager.Undo();
            check(wait(previous) && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES,
                "restore older dedicated generation as well; no user bin item is selected");
        }
    }
    manager.Stop(); DestroyWindow(owner);
    return failed ? 1 : 0;
}
