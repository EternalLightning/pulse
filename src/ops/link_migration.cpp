// SPDX-License-Identifier: Apache-2.0
#include "ops_manager.h"
#include "link_migration.h"
#include "transfer_link_destinations.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/path_utils.h"
#include "../fs/fs_enum.h"

#include <filesystem>
#include <objbase.h>

namespace pulse::ops {
namespace {
using l10n::Pick;
namespace fsys = std::filesystem;

LinkMigrationResult Failure(DWORD error, std::wstring message = {}) {
    const HRESULT hr = HRESULT_FROM_WIN32(error ? error : ERROR_GEN_FAILURE);
    if (message.empty()) message = format::FileOperationErrorText(hr);
    return {hr, std::move(message)};
}

std::wstring FinalPath(HANDLE handle) {
    std::wstring path(32768, L'\0');
    const DWORD size = GetFinalPathNameByHandleW(handle, path.data(), static_cast<DWORD>(path.size()), VOLUME_NAME_NT);
    if (!size || size >= path.size()) return {};
    path.resize(size);
    return path;
}

bool Inside(std::wstring_view parent, std::wstring_view child) {
    return path::EqualInsensitive(parent, child) || !path::RelativeDescendantPath(parent, child).empty();
}

bool LocalDrive(const std::wstring& value) {
    return value[1] == L':' && GetDriveTypeW(value.substr(0, 3).c_str()) != DRIVE_REMOTE;
}

// Prepare a symbolic link beside the source before starting a potentially large
// cross-volume move. Only publish it under the original name after Shell succeeds.
struct PendingSymbolicLink {
    DestinationGuard::Handle handle;
    std::wstring path;

    DWORD Prepare(LinkType type, const std::wstring& source, const std::wstring& target,
        decltype(&CreateFileSystemLink) create_link) {
        GUID id{};
        wchar_t name[40]{};
        if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, ARRAYSIZE(name))) return ERROR_GEN_FAILURE;
        const auto temp = path::ParentDirectory(source) / (std::wstring(L".pulse-link-") + name);
        auto full = fs::NormalizePath(temp.native());
        if (const DWORD error = create_link(type, temp.native(), target)) return error;
        path = std::move(full);
        DestinationGuard::Handle opened(CreateFileW(path.c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (opened.get() == INVALID_HANDLE_VALUE) return GetLastError();
        FILE_ATTRIBUTE_TAG_INFO info{};
        if (!GetFileInformationByHandleEx(opened.get(), FileAttributeTagInfo, &info, sizeof(info))) return GetLastError();
        if (info.ReparseTag != IO_REPARSE_TAG_SYMLINK ||
            ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) != (type == LinkType::DirectorySymbolic))
            return ERROR_FILE_INVALID;
        handle = std::move(opened);
        return ERROR_SUCCESS;
    }

    DWORD Commit(const std::wstring& source, const FileIdentity& expected) {
        DestinationGuard::Handle resolved(CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (resolved.get() == INVALID_HANDLE_VALUE) return GetLastError();
        FileIdentity actual;
        if (!ReadFileIdentity(resolved.get(), actual) || actual != expected) return ERROR_FILE_INVALID;
        if (!DestinationGuard::RenameHandle(handle.get(), source)) {
            const DWORD error = GetLastError();
            return error ? error : ERROR_GEN_FAILURE;
        }
        handle.reset();
        return ERROR_SUCCESS;
    }

    ~PendingSymbolicLink() {
        if (!handle) return;
        FILE_DISPOSITION_INFO remove{TRUE};
        SetFileInformationByHandle(handle.get(), FileDispositionInfo, &remove, sizeof(remove));
    }
};

}

LinkMigrationResult MigrateWithLink(const std::wstring& source, const std::wstring& folder,
    const MigrationMove& move, decltype(&CreateFileSystemLink) create_link) {
    if (source.empty() || folder.empty() || LinkMigrationPath(source, true) != source ||
        LinkMigrationPath(folder, false) != folder) return Failure(ERROR_INVALID_NAME);
    const auto source_path = fs::NormalizePath(source);
    const auto folder_path = fs::NormalizePath(folder);
    // A handle on the resolved folder alone does not protect a junction along
    // the route. Keep both routes stable through the move, link and rollback.
    TransferLinkDestinations routes;
    std::wstring failed_path;
    if (!routes.Inspect(path::ParentDirectory(source_path).native()) || !routes.Inspect(folder_path) ||
        !routes.Pin(failed_path, true)) return Failure(ERROR_FILE_INVALID);
    const auto target = (fsys::path(folder) / fsys::path(source).filename()).wstring();
    const auto target_path = fs::NormalizePath(target);
    auto original = FileObjectReference::Open(source_path);
    if (!original.Get()) return Failure(GetLastError());
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(original.Get(), &info)) return Failure(GetLastError());
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
        return Failure(ERROR_NOT_SUPPORTED, Pick(L"请选择实际文件或文件夹，不能迁移链接或占位符。",
            L"Select a regular file or folder. Links and placeholders cannot be moved here."));
    const bool directory = (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const HANDLE raw = CreateFileW(folder_path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return Failure(GetLastError());
    DestinationGuard::Handle destination(raw);
    BY_HANDLE_FILE_INFORMATION dest_info{};
    if (!GetFileInformationByHandle(raw, &dest_info)) return Failure(GetLastError());
    if (!(dest_info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return Failure(ERROR_DIRECTORY, Pick(L"请选择现有的目标文件夹。", L"Choose an existing destination folder."));
    const auto real_source = FinalPath(original.Get());
    const auto real_folder = FinalPath(raw);
    if (real_source.empty() || real_folder.empty()) return Failure(ERROR_CANT_ACCESS_FILE);
    if (path::EqualInsensitive(source, target) ||
        path::EqualInsensitive(fsys::path(real_source).parent_path().native(), real_folder))
        return Failure(ERROR_INVALID_PARAMETER, Pick(L"请选择与原位置不同的目标文件夹。", L"Choose a different destination folder."));
    if (directory && (Inside(source, folder) || Inside(real_source, real_folder)))
        return Failure(ERROR_INVALID_PARAMETER, Pick(L"目标文件夹不能是源文件夹或其子文件夹。",
            L"Choose a destination outside the source folder."));
    if (GetFileAttributesW(target_path.c_str()) != INVALID_FILE_ATTRIBUTES)
        return Failure(ERROR_ALREADY_EXISTS, Pick(L"目标文件夹中已有同名项。请选择其他文件夹。",
            L"An item with this name already exists. Choose another destination folder."));
    if (const DWORD error = GetLastError(); error != ERROR_FILE_NOT_FOUND) return Failure(error);

    const bool same_volume = info.dwVolumeSerialNumber == dest_info.dwVolumeSerialNumber;
    LinkType type = !directory ? LinkType::FileSymbolic :
        LocalDrive(source) && LocalDrive(folder) ? LinkType::Junction : LinkType::DirectorySymbolic;
    PendingSymbolicLink pending;
    if (type != LinkType::Junction) {
        const DWORD error = pending.Prepare(type, source, target, create_link);
        if (error && !pending.path.empty())
            return Failure(error, Pick(L"无法验证临时链接，源项目未移动。请检查此路径。\n",
                L"Could not verify the temporary link. Nothing was moved. Check this path.\n") +
                path::StripExtendedPathPrefix(pending.path));
        if (error == ERROR_PRIVILEGE_NOT_HELD) {
            if (directory || !same_volume)
                return Failure(error, Pick(L"创建符号链接需要 Windows 开发人员模式或管理员权限。未移动源项目。",
                    L"Enable Windows Developer Mode or use administrator privileges for symbolic links. Nothing was moved."));
            type = LinkType::FileHard;
        } else if (error) return Failure(error);
    }

    const HRESULT moved = move(source, target, original.identity);
    if (FAILED(moved)) {
        auto message = format::FileOperationErrorText(moved);
        if (GetFileAttributesW(target_path.c_str()) != INVALID_FILE_ATTRIBUTES)
            message += Pick(L" 迁移未完成，请检查原位置和目标位置。\n", L" Move incomplete. Check both locations.\n") +
                source + L"\n" + target;
        return {moved, std::move(message)};
    }

    DestinationGuard::Handle output(CreateFileW(target_path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    FileIdentity moved_id;
    BY_HANDLE_FILE_INFORMATION moved_info{};
    if (output.get() == INVALID_HANDLE_VALUE || !ReadFileIdentity(output.get(), moved_id) || !moved_id.Valid() ||
        !GetFileInformationByHandle(output.get(), &moved_info) ||
        (moved_info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        ((moved_info.dwFileAttributes ^ info.dwFileAttributes) & FILE_ATTRIBUTE_DIRECTORY) ||
        (same_volume && !original.Matches(output.get())))
        return Failure(ERROR_FILE_INVALID, Pick(L"无法确认移动后的项目，未创建链接。请检查目标位置。\n",
            L"Could not verify the moved item. No link was created. Check the destination.\n") + target);
    // After a cross-volume move the original name may still be delete-pending.
    original.handle.reset();
    const DWORD error = pending.handle ? pending.Commit(source_path, moved_id) : create_link(type, source, target);
    if (!error) {
        if (type == LinkType::Junction)
            return {S_OK, Pick(L"迁移完成，已在原位置创建目录联接。", L"Moved and created a junction at the original location.")};
        if (type == LinkType::FileHard)
            return {S_OK, Pick(L"迁移完成，已在原位置创建硬链接。", L"Moved and created a hard link at the original location.")};
        return {S_OK, Pick(L"迁移完成，已在原位置创建符号链接。", L"Moved and created a symbolic link at the original location.")};
    }

    // Never overwrite an item that appeared in the gap, or roll back a replacement.
    const HRESULT failure = HRESULT_FROM_WIN32(error);
    const bool vacant = GetFileAttributesW(source_path.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetLastError() == ERROR_FILE_NOT_FOUND;
    output.reset();
    if (vacant && SUCCEEDED(move(target, source, moved_id)))
        return {failure, Pick(L"创建链接失败，已移回原位置。", L"Link creation failed. The item was moved back. ") +
            format::FileOperationErrorText(failure)};
    return {failure, Pick(L"创建链接失败，无法自动移回。请检查原位置和目标位置。\n",
        L"Could not create the link or restore the item. Check both locations.\n") +
        source + L"\n" + target + L"\n" + format::FileOperationErrorText(failure)};
}

void OpsManager::RunLinkMigration(const OpRequest& req) {
    const auto move = [&](const std::wstring& source, const std::wstring& target, const FileIdentity& identity) -> HRESULT {
        ipc::ShellOperationRequest operation;
        operation.kind = ipc::ShellOperationKind::Move;
        operation.collision = ipc::ShellCollisionPolicy::Fail;
        operation.items.push_back({source, target, identity, {}});
        SetStatus([&](OpStatus& status) {
            if (status.phase == OpPhase::Scanning) status.phase = OpPhase::Running;
            status.total_items = 1;
            status.current_item = source;
            status.summary = Pick(L"正在迁移…", L"Moving and linking…");
        });
        ShellCompletion result;
        if (!DispatchShellOperation(std::move(operation), result) || result.cancelled)
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        const HRESULT hr = static_cast<HRESULT>(result.hr);
        if (FAILED(hr)) return hr;
        if (result.shell_items.empty()) return E_UNEXPECTED;
        const auto& root = result.shell_items.front();
        if (FAILED(root.hr) || root.skipped || !path::EqualInsensitive(root.source, source) ||
            !path::EqualInsensitive(root.destination, target)) return E_UNEXPECTED;
        return S_OK;
    };
    LinkMigrationResult result{E_INVALIDARG, {}};
    try {
        if (req.type == OpType::Move && req.sources.size() == 1 && !req.is_undo)
            result = MigrateWithLink(req.sources.front(), req.dest_dir, move);
    } catch (const std::bad_alloc&) {
        result.hr = E_OUTOFMEMORY;
    }
    if (result.message.empty()) result.message = format::FileOperationErrorText(result.hr);
    const bool success = SUCCEEDED(result.hr);
    const bool cancelled = result.hr == HRESULT_FROM_WIN32(ERROR_CANCELLED);
    SetStatus([&](OpStatus& status) {
        if (!status.active) return;
        status.active = false;
        ++status.completed_ops;
        status.phase = success ? OpPhase::Completed : cancelled ? OpPhase::Cancelled : OpPhase::Failed;
        status.summary = result.message;
        status.failure_hr = cancelled ? S_OK : result.hr;
        if (success) {
            status.completed_items = status.total_items = 1;
            status.percent = 100.0f;
            // Refresh both folders without recording a plain move inverse over the new link.
            CompletedOperation completed;
            completed.task_id = status.task_id;
            completed.type = OpType::Move;
            completed.sources = req.sources;
            completed.destinations.push_back((fsys::path(req.dest_dir) / fsys::path(req.sources.front()).filename()).wstring());
            completions_.push_back(std::move(completed));
        } else if (!cancelled) status.last_error = result.message;
    });
    req.link_migration_completed(result.hr, std::move(result.message));
}
}
