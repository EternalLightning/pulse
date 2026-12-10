// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace pulse::app {

inline constexpr wchar_t kStartupArgument[] = L"--startup";
inline constexpr wchar_t kArchiveShellArgument[] = L"--archive-shell";
inline constexpr std::size_t kMaxLaunchPathChars = 32768;

struct ArchiveShellRequest {
    std::wstring action;
    std::wstring path;
};

std::wstring StartupCommandLine(const std::wstring& executable);
bool StartupCommandNeedsRepair(const std::wstring& command, const std::wstring& executable);
void CaptureStartupOpenPath(std::wstring_view argument, bool last, std::wstring& path);
std::optional<ArchiveShellRequest> ParseArchiveShellRequest(std::wstring_view action, std::wstring_view path);

} // namespace pulse::app
