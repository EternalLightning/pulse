// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "text_decode.h"
#include "../fs/cloud_state.h"

namespace pulse::text {

// Background text and document readers also reject redirection and devices.
// Provider progress and pin intent alone do not establish data availability.
constexpr bool IsLocalContentFile(DWORD attrs) noexcept {
    return !fs::IsCloudPlaceholder(attrs) &&
        !(attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
}

// A queued file can become online-only before the worker opens it. Check both
// the name and the opened handle before handing any bytes to a decoder.
inline HANDLE OpenLocalContentFile(const wchar_t* path, DWORD sharing, BY_HANDLE_FILE_INFORMATION& info) {
    const DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return INVALID_HANDLE_VALUE;
    if (!IsLocalContentFile(attrs)) {
        SetLastError(ERROR_FILE_OFFLINE);
        return INVALID_HANDLE_VALUE;
    }
    HANDLE file = CreateFileW(path, GENERIC_READ, sharing, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_NO_RECALL | FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return file;
    const bool queried = GetFileInformationByHandle(file, &info) != FALSE;
    if (queried && IsLocalContentFile(info.dwFileAttributes)) return file;
    const DWORD error = queried ? ERROR_FILE_OFFLINE : GetLastError();
    CloseHandle(file);
    SetLastError(error);
    return INVALID_HANDLE_VALUE;
}

bool ReadLocalTextFile(const std::wstring& path, uint64_t maximum_bytes, std::wstring& output,
                       uint64_t& bytes_read, DWORD* error, Encoding encoding);

} // namespace pulse::text
