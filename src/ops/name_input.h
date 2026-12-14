// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "file_identity.h"
#include <cstdint>
#include <string>

namespace pulse::ops {

// A toast may stay open indefinitely. Keep the identity, not a live volume handle.
struct NameRetryAnchor {
    FileIdentity identity;
    FILETIME created{};
    DWORD kind = 0;

    bool Valid() const noexcept { return identity.Valid(); }
    bool Matches(const NameRetryAnchor& current) const noexcept {
        return Valid() && identity == current.identity && kind == current.kind &&
               CompareFileTime(&created, &current.created) == 0;
    }

    static NameRetryAnchor Read(HANDLE handle, const FileIdentity& id) {
        BY_HANDLE_FILE_INFORMATION info{};
        if (!handle || !id.Valid() || !GetFileInformationByHandle(handle, &info)) return {};
        return {id, info.ftCreationTime, info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)};
    }

    // Follow the directory's final junction, as creating a child does.
    static NameRetryAnchor Directory(const std::wstring& path) {
        const auto handle = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE |
            FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return {};
        FileIdentity id;
        const auto result = ReadFileIdentity(handle, id) ? Read(handle, id) : NameRetryAnchor{};
        CloseHandle(handle);
        return result;
    }
};

// Session-only. The input may differ from the actual leaf after suffix inference.
struct NameInput {
    uint64_t origin = 0;
    uint64_t navigation = 0;
    std::wstring location;
    std::wstring text;
    bool text_document = false;
    bool directory = false;
    NameRetryAnchor retry_anchor; // parent directory for creation, original item for rename
};

inline bool IsNameCollision(HRESULT hr) noexcept {
    return hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS) || hr == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS);
}

} // namespace pulse::ops
