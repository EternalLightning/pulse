// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_internal.h"
#include "context_menu.h"
#include "../fs/drive_kind.h"
#include "../fs/fs_enum.h"
#include "../ops/clipboard.h"
#include "../common/path_utils.h"

namespace pulse {

void ShowBreadcrumbMenu(AppState& s, std::wstring path, POINT screen_pt) {
    if (path.empty() || !EnsureMenu(s)) return;
    s.context_menu.Close();
    const bool filesystem = !fs::IsVirtualPath(path);
    const bool drive = path::IsDriveRootPath(path);
    // Keep the clicked path across TrackPopup's nested message loop. Selection
    // commands target file rows and must not be used for breadcrumb ancestors.
    auto items = app::BuildBreadcrumbMenu(filesystem, drive, fs::IsOpticalDriveRoot(path));
    const app::CopyPathTarget copy_targets[] = {{path, true}};
    app::ConfigureCopyPathMenu(items, copy_targets);
    const int command = s.menu->TrackPopup(screen_pt, std::move(items));
    if (HandleCopyPathMenuCommand(command, copy_targets, s.hwnd)) return;
    const std::wstring shell_path = ClipboardPath(path);
    switch (command) {
    case app::CmdOpenInNewTab:
        NewTab(s, path);
        break;
    case app::CmdOpen:
        NavigateTo(s, path, ui::SurfaceMotion::Backward);
        break;
    case app::CmdCopy:
        if (filesystem && !drive) ops::WriteClipboard({shell_path}, false);
        break;
    case app::CmdOpenTerminal:
        if (filesystem) s.ops.OpenTerminal(shell_path);
        break;
    case app::CmdProperties:
        if (filesystem) s.ops.ShowProperties(shell_path);
        break;
    case app::CmdEjectDrive:
        s.ops.ExecuteVerb(path, L"eject");
        break;
    default:
        break;
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

} // namespace pulse
