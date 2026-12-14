// SPDX-License-Identifier: Apache-2.0
#include "create_link.h"

#include "../common/file_create.h"
#include "../common/file_name.h"
#include "../common/path_utils.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <winioctl.h>

namespace pulse::ops {
namespace {
namespace fs = std::filesystem;

bool DrivePath(std::wstring_view value) {
    return value.size() >= 3 && path::IsDriveRootPath(value.substr(0, 3));
}

bool UncPath(std::wstring_view value) {
    if (!value.starts_with(L"\\\\")) return false;
    const auto server_end = value.find(L'\\', 2);
    return server_end > 2 && server_end < value.size() - 1 && value[server_end + 1] != L'\\';
}

bool AbsolutePath(std::wstring_view value) {
    return DrivePath(value) || UncPath(value);
}

std::wstring CleanPath(std::wstring value) {
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"')
        value = value.substr(1, value.size() - 2);
    std::replace(value.begin(), value.end(), L'/', L'\\');
    if (value.starts_with(L"\\\\?\\")) {
        value = path::StripExtendedPathPrefix(value);
        if (!AbsolutePath(value)) return {};
    }
    if (value.starts_with(L"\\\\.\\") || value.find_first_of(L"\"<>|*?") != value.npos ||
        value.find(L'\0') != value.npos) return {};
    const size_t colon_start = DrivePath(value) ? 2 : 0;
    return value.find(L':', colon_start) == value.npos ? value : std::wstring{};
}

std::wstring FullPath(const std::wstring& value) {
    wchar_t full[32768];
    const DWORD length = GetFullPathNameW(value.c_str(), ARRAYSIZE(full), full, nullptr);
    return length && length < ARRAYSIZE(full) ? std::wstring(full, length) : std::wstring{};
}

std::wstring LinkDestination(const std::wstring& value) {
    const auto cleaned = CleanPath(value);
    if (!AbsolutePath(cleaned) || !path::IsValidFileName(fs::path(cleaned).filename().native())) return {};
    const auto full = FullPath(cleaned);
    const auto path = fs::path(full);
    if (UncPath(full) && path.parent_path() == path.root_path()) return {};
    return full;
}

std::wstring Extended(const std::wstring& value) {
    return UncPath(value) ? L"\\\\?\\UNC\\" + value.substr(2) : L"\\\\?\\" + value;
}

DWORD CreateJunction(const std::wstring& link, const std::wstring& target) {
    struct MountPoint {
        DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
        WORD length = 0, reserved = 0;
        WORD substitute_offset = 0, substitute_length = 0;
        WORD print_offset = 0, print_length = 0;
        wchar_t paths[(MAXIMUM_REPARSE_DATA_BUFFER_SIZE - 16) / sizeof(wchar_t)]{};
    } data;
    const std::wstring substitute = L"\\??\\" + target;
    if (substitute.size() + target.size() + 2 > std::size(data.paths)) return ERROR_FILENAME_EXCED_RANGE;
    const size_t print_offset = substitute.size() + 1;
    data.substitute_length = static_cast<WORD>(substitute.size() * sizeof(wchar_t));
    data.print_offset = static_cast<WORD>(print_offset * sizeof(wchar_t));
    data.print_length = static_cast<WORD>(target.size() * sizeof(wchar_t));
    data.length = static_cast<WORD>(8 + data.print_offset + data.print_length + sizeof(wchar_t));
    std::copy(substitute.begin(), substitute.end(), data.paths);
    std::copy(target.begin(), target.end(), data.paths + print_offset);

    static_assert(offsetof(MountPoint, paths) == 16);
    HANDLE directory = CreateDirectoryHandle(link, true);
    if (!directory) return GetLastError();
    DWORD ignored = 0;
    const bool created = DeviceIoControl(directory, FSCTL_SET_REPARSE_POINT, &data, data.length + 8u,
        nullptr, 0, &ignored, nullptr) != FALSE;
    const DWORD error = created ? ERROR_SUCCESS : GetLastError();
    if (!created) {
        // Roll back through the handle of the directory we just created.
        FILE_DISPOSITION_INFO remove{TRUE};
        if (!SetFileInformationByHandle(directory, FileDispositionInfo, &remove, sizeof(remove))) {
            const DWORD cleanup_error = GetLastError();
            CloseHandle(directory);
            return cleanup_error;
        }
    }
    CloseHandle(directory);
    return error;
}
}

bool IsLinkDestinationPath(const std::wstring& value) {
    return !LinkDestination(value).empty();
}

std::wstring LinkMigrationPath(std::wstring value, bool source) {
    value = CleanPath(std::move(value));
    if (!AbsolutePath(value)) return {};
    while (value.size() > 3 && value.back() == L'\\') value.pop_back();
    if (source) return LinkDestination(value);
    return FullPath(value);
}

DWORD CreateFileSystemLink(LinkType type, std::wstring link, std::wstring target) {
    link = LinkDestination(link);
    target = CleanPath(std::move(target));
    if (link.empty() || target.empty()) return ERROR_INVALID_NAME;
    const fs::path target_path(target);
    const bool absolute = AbsolutePath(target);
    if (!absolute && target_path.has_root_path()) return ERROR_INVALID_NAME;
    const auto resolved = FullPath(absolute ? target : (fs::path(link).parent_path() / target_path).native());
    if (resolved.empty() || path::EqualInsensitive(link, resolved)) return ERROR_INVALID_NAME;

    const auto destination = Extended(link);
    if (type == LinkType::FileHard)
        return CreateHardLinkW(destination.c_str(), Extended(resolved).c_str(), nullptr) ? ERROR_SUCCESS : GetLastError();
    if (type == LinkType::Junction) {
        if (!DrivePath(resolved) || !DrivePath(link) || GetDriveTypeW(resolved.substr(0, 3).c_str()) == DRIVE_REMOTE ||
            GetDriveTypeW(link.substr(0, 3).c_str()) == DRIVE_REMOTE) return ERROR_NOT_SUPPORTED;
        const DWORD attributes = GetFileAttributesW(Extended(resolved).c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) return GetLastError();
        if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return ERROR_DIRECTORY;
        return CreateJunction(destination, resolved);
    }

    constexpr DWORD unprivileged = SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE;
    const DWORD flags = type == LinkType::DirectorySymbolic ? SYMBOLIC_LINK_FLAG_DIRECTORY : 0;
    const auto symbolic_target = absolute ? Extended(resolved) : target;
    if (CreateSymbolicLinkW(destination.c_str(), symbolic_target.c_str(), flags | unprivileged)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    if (error != ERROR_INVALID_PARAMETER) return error;
    return CreateSymbolicLinkW(destination.c_str(), symbolic_target.c_str(), flags) ? ERROR_SUCCESS : GetLastError();
}
}
