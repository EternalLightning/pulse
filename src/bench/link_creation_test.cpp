// SPDX-License-Identifier: Apache-2.0
#include "../ops/create_link.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {
namespace fs = std::filesystem;
using pulse::ops::CreateFileSystemLink;
using pulse::ops::LinkType;

int failures = 0;
void Check(bool ok, const char* message, DWORD error = ERROR_SUCCESS) {
    std::printf("[%s] %s (Win32 %lu)\n", ok ? "PASS" : "FAIL", message, error);
    failures += !ok;
}

DWORD Tag(const fs::path& path) {
    WIN32_FIND_DATAW data{};
    const HANDLE find = FindFirstFileW(path.c_str(), &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    FindClose(find);
    return data.dwReserved0;
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const fs::path root = fs::absolute(fs::path(argv[1])) /
        (L"link-create-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    const auto folder = root / L"目录";
    if (!fs::create_directories(folder)) return 2;
    const auto file = folder / L"target file.txt";
    std::ofstream(file) << "test";
    const auto hard = root / L"hard.txt";
    const auto junction = root / L"junction";
    const auto file_symlink = root / L"file-link.txt";
    const auto dir_symlink = root / L"folder-link";
    const auto missing_symlink = root / L"missing-link";
    const auto equivalent = [](const fs::path& a, const fs::path& b) {
        std::error_code error;
        return fs::equivalent(a, b, error);
    };

    DWORD error = CreateFileSystemLink(LinkType::FileHard, hard.native(), L"目录\\target file.txt");
    Check(!error && equivalent(file, hard), "relative hard link shares the target file identity", error);
    error = CreateFileSystemLink(LinkType::Junction, junction.native(), folder.native());
    Check(!error && Tag(junction) == IO_REPARSE_TAG_MOUNT_POINT &&
        equivalent(junction / file.filename(), file), "junction resolves to the directory target", error);
    error = CreateFileSystemLink(LinkType::Junction, junction.native(), root.native());
    Check(error && equivalent(junction / file.filename(), file), "existing junction is left intact", error);
    const auto bad_junction = root / L"invalid";
    error = CreateFileSystemLink(LinkType::Junction, bad_junction.native(), file.native());
    Check(error == ERROR_DIRECTORY && !fs::exists(bad_junction), "junction rejects a file target", error);
    error = CreateFileSystemLink(LinkType::FileHard, hard.native(), file.native());
    Check(error && equivalent(file, hard), "existing hard link is left intact", error);
    error = CreateFileSystemLink(LinkType::FileHard, file.native(), file.native());
    Check(error == ERROR_INVALID_NAME, "link path cannot equal the target", error);
    Check(!pulse::ops::IsLinkDestinationPath(L"C:drive-relative") &&
        !pulse::ops::IsLinkDestinationPath(L"\\\\server\\share") &&
        !pulse::ops::IsLinkDestinationPath(L"C:\\folder\\") &&
        pulse::ops::IsLinkDestinationPath(L"\"C:/folder/link 名\"") &&
        pulse::ops::IsLinkDestinationPath(L"\\\\?\\UNC\\server\\share\\link"),
        "destination requires a full new item path");

    error = CreateFileSystemLink(LinkType::FileSymbolic, file_symlink.native(), L"目录\\target file.txt");
    if (error == ERROR_PRIVILEGE_NOT_HELD) {
        std::puts("[SKIP] Windows token cannot create symbolic links");
    } else {
        Check(!error && Tag(file_symlink) == IO_REPARSE_TAG_SYMLINK && equivalent(file_symlink, file),
            "file symbolic link resolves its target relative to the link", error);
        error = CreateFileSystemLink(LinkType::DirectorySymbolic, dir_symlink.native(), folder.native());
        Check(!error && Tag(dir_symlink) == IO_REPARSE_TAG_SYMLINK &&
            equivalent(dir_symlink / file.filename(), file), "directory symbolic link resolves its absolute target", error);
        error = CreateFileSystemLink(LinkType::FileSymbolic, missing_symlink.native(), L"absent");
        Check(!error && Tag(missing_symlink) == IO_REPARSE_TAG_SYMLINK && !fs::exists(missing_symlink),
            "symbolic link can point to a missing target", error);
    }

    DeleteFileW(missing_symlink.c_str());
    DeleteFileW(file_symlink.c_str());
    DeleteFileW(hard.c_str());
    RemoveDirectoryW(dir_symlink.c_str());
    RemoveDirectoryW(junction.c_str());
    DeleteFileW(file.c_str());
    RemoveDirectoryW(folder.c_str());
    Check(RemoveDirectoryW(root.c_str()) != FALSE, "fixture directory is empty after cleanup");
    return failures ? 1 : 0;
}
