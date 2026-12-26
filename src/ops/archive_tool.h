// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "archive.h"
#include <string_view>

namespace pulse::ops {
inline ArchiveFileVersion ArchiveVersion(const BY_HANDLE_FILE_INFORMATION& info) {
    const auto combine = [](DWORD high, DWORD low) { return (uint64_t{high} << 32) | low; };
    return {info.dwVolumeSerialNumber, combine(info.nFileIndexHigh, info.nFileIndexLow),
        combine(info.nFileSizeHigh, info.nFileSizeLow),
        combine(info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime)};
}

struct ArchiveToolResult {
    ArchiveOutcome outcome = ArchiveOutcome::Failed;
    std::optional<DWORD> exit_code;
    std::wstring output;
};

ArchiveToolResult RunArchiveTool(std::vector<std::wstring> args, const std::atomic_bool* cancel,
    const ArchiveProgressCallback& progress, const std::wstring& directory = {},
    const std::wstring& password = {}, uint64_t input_bytes = 0);
} // namespace pulse::ops
