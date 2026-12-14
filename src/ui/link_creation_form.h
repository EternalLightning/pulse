// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../common/localization.h"

#include <array>
#include <string>
#include <string_view>

namespace pulse::ui {
enum LinkCreationControl {
    LinkTypeChoice, LinkTargetPath, LinkDestinationPath, LinkBrowseTarget, LinkBrowseDestination, LinkCreate, LinkBrowseSourceFolder
};

enum LinkCardIndex { LinkManualCard, LinkMigrationCard, LinkCardCount };

struct LinkCardView {
    std::array<std::wstring, 2> paths;
    std::wstring status;
    int type = 0;
    int focused_path = -1;
    bool ready = false;
    bool error = false;
    bool pending = false;
};
using LinkCreationView = std::array<LinkCardView, LinkCardCount>;

inline std::array<std::wstring_view, 4> LinkCreationTypes() {
    return {
        l10n::Pick(L"文件符号链接（mklink）", L"File symbolic link (mklink)"),
        l10n::Pick(L"目录符号链接（mklink /D）", L"Directory symbolic link (mklink /D)"),
        l10n::Pick(L"文件硬链接（mklink /H）", L"File hard link (mklink /H)"),
        l10n::Pick(L"目录联接（mklink /J）", L"Directory junction (mklink /J)"),
    };
}
inline const std::wstring& LinkActionLabel(int card) {
    using I = l10n::StringId;
    return l10n::Get(card == LinkMigrationCard ? I::SettingsLinkMigration : I::SettingsCreateLink);
}
inline std::wstring_view LinkMigrationDescription() {
    return l10n::Pick(L"保留原名移入目标文件夹，并在原位置创建链接。",
        L"Move the item under its original name and leave a link in its place.");
}
inline std::wstring_view LinkTargetPathHint() {
    return l10n::Pick(L"相对路径以新链接所在文件夹为基准。", L"Relative paths start from the new link’s folder.");
}
inline const wchar_t* LinkBrowseFileTitle() { return l10n::Pick(L"文件…", L"File…"); }
inline const wchar_t* LinkBrowseFolderTitle() { return l10n::Pick(L"文件夹…", L"Folder…"); }
}
