// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/localization.h"

#include <array>
#include <string>
#include <string_view>

namespace pulse::ui {
enum LinkCreationControl {
    LinkTypeChoice, LinkTargetPath, LinkDestinationPath, LinkBrowseTarget, LinkBrowseDestination, LinkCreate
};

struct LinkCreationView {
    std::array<std::wstring, 2> paths;
    std::wstring status;
    int type = 0;
    int focused_path = -1;
    bool ready = false;
    bool error = false;
};

inline std::array<std::wstring_view, 4> LinkCreationTypes() {
    return {
        l10n::Pick(L"文件符号链接（mklink）", L"File symbolic link (mklink)"),
        l10n::Pick(L"目录符号链接（mklink /D）", L"Directory symbolic link (mklink /D)"),
        l10n::Pick(L"文件硬链接（mklink /H）", L"File hard link (mklink /H)"),
        l10n::Pick(L"目录联接（mklink /J）", L"Directory junction (mklink /J)"),
    };
}
inline std::wstring_view LinkTargetPathHint() {
    return l10n::Pick(L"相对路径以新链接所在文件夹为基准。", L"Relative paths start from the new link’s folder.");
}
}
