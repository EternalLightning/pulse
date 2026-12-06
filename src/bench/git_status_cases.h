// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../ui/ui_renderer.h"

namespace pulse::bench {

template<class Check>
void CheckGitStatusParsing(Check check) {
    constexpr char porcelain[] =
        " M 文件.txt\0"
        "R  renamed/with space.txt\0old/deleted.txt\0"
        "C  copy.txt\0source.txt\0"
        "?? untracked/\0"
        "?? mixed/untracked.txt\0"
        " D mixed/deleted.txt\0"
        " M conflicted/modified.txt\0"
        "AA conflicted/added.txt\0"
        " D outside/deleted.txt\0"
        " T type-change.txt\0";
    const std::string_view output(porcelain, sizeof(porcelain) - 1);
    const fs::GitStatuses root{
        {L"文件.txt", L'M'}, {L"renamed", L'R'}, {L"old", L'R'}, {L"copy.txt", L'A'},
        {L"untracked", L'U'}, {L"mixed", L'D'}, {L"conflicted", L'!'},
        {L"outside", L'D'}, {L"type-change.txt", L'M'}};
    const fs::GitStatuses nested{{L"untracked.txt", L'U'}, {L"deleted.txt", L'D'}};
    check(fs::ParseGitStatuses(output, L"") == root,
        L"Git status maps changes and rolls up folders by priority");
    check(fs::ParseGitStatuses(output, L"MIXED/") == nested,
        L"Git status scopes porcelain paths to the displayed directory");
    constexpr char restored_source[] = "R  dir/new.txt\0dir/old.txt\0?? dir/old.txt\0";
    const fs::GitStatuses renamed{{L"new.txt", L'R'}, {L"old.txt", L'U'}};
    check(fs::ParseGitStatuses({restored_source, sizeof(restored_source) - 1}, L"dir/") == renamed,
        L"Git rename keeps a recreated source file untracked");
    check(fs::ParseGitStatuses(output.substr(0, output.size() - 1), L"").empty(),
        L"Git status discards incomplete porcelain output");
    ui::PaneViewModel pane;
    pane.git_status_column = true;
    pane.git_statuses = std::make_shared<const fs::GitStatuses>(root);
    ui::ListEntryView entry;
    entry.name = L"文件.txt";
    check(pane.ShowStatusColumn() && pane.GitStatusForRow(entry) == L'M',
        L"Details status cell displays Git for a repository row");
    pane.cloud_status_column = true;
    check(pane.ShowStatusColumn() && pane.GitStatusForRow(entry) == 0,
        L"Details status cell reserves cloud rows for sync status");
}

} // namespace pulse::bench
