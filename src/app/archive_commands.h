// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <string_view>
#include <vector>
#include "../ui/fluent_menu.h"

namespace pulse {
struct AppState;
namespace app { struct Tab; }

ui::FluentMenuItem ArchiveMenuItem(int command, bool enabled = true);
std::vector<ui::FluentMenuItem> ArchiveViewMenu(const app::Tab& tab, bool background);
void AppendArchiveFileCommands(std::vector<ui::FluentMenuItem>& items, const app::Tab& tab,
    const std::vector<std::wstring>& paths);
void RunArchiveCommand(AppState& state, int command);
void RunArchiveShellAction(AppState& state, std::wstring_view action, const std::wstring& path);
} // namespace pulse
