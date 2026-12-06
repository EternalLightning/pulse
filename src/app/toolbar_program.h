// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/file_name.h"
#include <algorithm>
#include <cwchar>
#include <span>
#include <string>

namespace pulse::app {

inline constexpr int kToolbarProgramCommandFirst = 0x10000000;
inline constexpr int kToolbarProgramCommandEnd = 0x20000000;
inline constexpr wchar_t kToolbarProgramGlyph[] = L"\xE71D";

struct ToolbarProgram {
    int command = 0;
    std::wstring path;
    bool operator==(const ToolbarProgram&) const = default;
};

inline const ToolbarProgram* FindToolbarProgram(std::span<const ToolbarProgram> programs, int command) {
    const auto match = std::find_if(programs.begin(), programs.end(), [=](const auto& program) {
        return program.command == command;
    });
    return match == programs.end() ? nullptr : &*match;
}

inline bool IsToolbarProgramPath(const std::wstring& path) {
    if (path.size() < 7 || path.size() >= 32767 ||
        path.find_first_of(L"<>\"|?*/") != std::wstring::npos ||
        std::ranges::any_of(path, [](wchar_t character) { return character < 32; })) return false;
    const bool drive = ((path[0] >= L'A' && path[0] <= L'Z') ||
        (path[0] >= L'a' && path[0] <= L'z')) && path[1] == L':' && path[2] == L'\\';
    if (!drive) {
        if (!path.starts_with(L"\\\\") || path[2] == L'.') return false;
        const auto server_end = path.find(L'\\', 2);
        if (server_end == 2 || server_end == std::wstring::npos) return false;
        const auto share_end = path.find(L'\\', server_end + 1);
        if (share_end == server_end + 1 || share_end == std::wstring::npos) return false;
    }
    if (path.find(L':', drive ? 2 : 0) != std::wstring::npos) return false;
    const auto dot = path.find_last_of(L'.');
    return dot != std::wstring::npos &&
        (_wcsicmp(path.c_str() + dot, L".exe") == 0 || _wcsicmp(path.c_str() + dot, L".lnk") == 0);
}

inline std::wstring ToolbarProgramLabel(std::wstring_view program_path) {
    auto name = path::FileNameOf(program_path);
    if (name.size() > 4) name.resize(name.size() - 4);
    return name;
}

} // namespace pulse::app
