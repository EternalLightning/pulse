// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "startup_launch.h"
#include <windows.h>
#include <algorithm>

namespace pulse::app {
namespace {

bool IsArchiveShellPath(std::wstring_view path) {
    if (path.empty() || path.size() >= kMaxLaunchPathChars || path.back() == L'\\') return false;
    const bool extended = path.starts_with(L"\\\\?\\");
    if (extended) path.remove_prefix(4);
    const bool unc = extended
        ? (path.size() >= 4 && CompareStringOrdinal(path.data(), 4, L"UNC\\", 4, TRUE) == CSTR_EQUAL)
        : path.starts_with(L"\\\\");
    if (unc) {
        path.remove_prefix(extended ? 4 : 2);
        const auto server_end = path.find(L'\\');
        if (server_end == 0 || server_end == std::wstring_view::npos || path.substr(0, server_end) == L".")
            return false;
        const auto share_end = path.find(L'\\', server_end + 1);
        if (share_end == server_end + 1 || share_end == std::wstring_view::npos) return false;
    } else {
        if (path.size() < 4 || path[1] != L':' || path[2] != L'\\' ||
            !((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z'))) return false;
        path.remove_prefix(3);
    }
    return path.find_first_of(L"\"/<>:|?*") == std::wstring_view::npos &&
        std::ranges::none_of(path, [](wchar_t c) { return c < 32; });
}

} // namespace

std::wstring StartupCommandLine(const std::wstring& executable) {
    return executable.empty() ? std::wstring{} : L"\"" + executable + L"\" " + kStartupArgument;
}

bool StartupCommandNeedsRepair(const std::wstring& command, const std::wstring& executable) {
    if (command.empty() || executable.empty()) return false;
    const std::wstring legacy = L"\"" + executable + L"\"";
    return CompareStringOrdinal(command.data(), static_cast<int>(command.size()),
        legacy.data(), static_cast<int>(legacy.size()), TRUE) == CSTR_EQUAL;
}

void CaptureStartupOpenPath(std::wstring_view argument, bool last, std::wstring& path) {
    if (argument.empty() || argument.front() == L'-' ||
        CompareStringOrdinal(argument.data(), static_cast<int>(argument.size()),
            L"/Embedding", -1, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(argument.data(), static_cast<int>(argument.size()),
            L"/Automation", -1, TRUE) == CSTR_EQUAL) return;
    if (last || path.empty()) path.assign(argument);
}

std::optional<ArchiveShellRequest> ParseArchiveShellRequest(std::wstring_view action, std::wstring_view path) {
    if (action != L"extract" && action != L"extract-here" && action != L"extract-folder" &&
        action != L"test") return std::nullopt;
    if (!IsArchiveShellPath(path)) return std::nullopt;
    return ArchiveShellRequest{std::wstring(action), std::wstring(path)};
}

} // namespace pulse::app
