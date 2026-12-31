// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "app_ui_schedule.h"
#include "../ui/text_diff_window.h"
#include "archive_navigation.h"
#include "archive_commands.h"
#include "shell_registry_watch_context.h"
// app_commands.cpp — extracted from app_main.cpp.
#include "quick_access.h"
#include "app_column_view.h"
#include "app_pane_tools.h"
#include "../fs/directory_sync.h"
#include "../fs/drive_kind.h"
#include "../ui/toolbar_layout.h"
#include "app_internal.h"
#include "app_terminal.h"
#include "command_customization_ui.h"
#include "command_catalog.h"
#include "toolbar_menus.h"
#include "path_aliases_ui.h"
#include "../fs/shell_namespace.h"
#include "device_navigation.h"
#include "device_menu.h"
#include "cloud_commands.h"
#include "cloud_root_catalog.h"
#include "global_search_controller.h"
#include "folder_sizes_ui.h"
#include "../ui/lumatext_renderer.h"
#include "../ui/fluent_menu.h"
#include "../ui/file_view_menu.h"
#include "../ui/drag_drop.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/batch_rename_dialog.h"
#include "../ui/advanced_search_dialog.h"
#include "../ui/quick_preview_window.h"
#include "../ui/typography.h"
#include "../ui/color_picker.h"
#include "../common/localization.h"
#include "../common/text_format.h"
#include "../common/path_utils.h"
#include "../common/preview_extensions.h"
#include "../common/diagnostics_exporter.h"
#include "snapshot_patch.h"
#include "entry_sort.h"
#include "session.h"
#include "context_menu.h"
#include "app_change_tracking.h"
#include "view_mode_scroll_anchor.h"
#include "batch_rename.h"
#include "new_item_dialog.h"
#include "../ui/input_dialog.h"
#include "search_query.h"
#include "link_resolve.h"
#include "resource.h"
#include "../ops/clipboard.h"
#include "app_drop_shortcuts.h"
#include "../ui/animation_clock.h"
#include "../ipc/ctx_menu_util.h"
#include "app_file_picker.h"
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwctype>
#include <thread>
#include <unordered_set>

using namespace pulse;

namespace pulse {
void OpenFileInCurrentView(AppState& s, const std::wstring& path) {
    ui::PaneViewModel pane;
    if (s.pane) FillAppPaneViewModel(s, pane, *s.pane);
    if (!pane.snapshot || pane.content_results || (!pane.filter_map && !pane.filter_text.empty())) {
        s.ops.OpenWith(path);
        return;
    }
    s.ops.OpenWith(path, [snapshot = pane.snapshot, order = pane.filter_map,
        column = pane.sort_column, direction = pane.sort_direction, path] {
        std::wstring extension = PathFindExtensionW(path.c_str());
        for (auto& ch : extension) ch = static_cast<wchar_t>(std::towlower(ch));
        if (!preview::IsImageExtension(extension)) {
            PERCEIVED perceived = PERCEIVED_TYPE_UNSPECIFIED;
            PERCEIVEDFLAG flags = 0;
            if (extension.empty() || FAILED(AssocGetPerceivedType(extension.c_str(), &perceived, &flags, nullptr)) ||
                perceived != PERCEIVED_TYPE_IMAGE) return ImageOpenContext{};
        }
        ImageOpenContext context;
        context.column = column;
        context.direction = direction;
        const auto parent = fs::ParentPath(path);
        size_t bytes = 0;
        bool contains_target = false;
        const size_t count = order ? order->size() : snapshot->size();
        constexpr size_t max_ipc_array_items = 65536;
        for (size_t row = 0; row < count; ++row) {
            const size_t index = order ? static_cast<size_t>((*order)[row]) : row;
            if (index >= snapshot->size()) continue;
            const auto& entry = (*snapshot)[index];
            if (entry.is_dir || entry.change_record_only || entry.full_path.empty() ||
                !pulse::path::EqualInsensitive(fs::ParentPath(entry.full_path), parent)) continue;
            bytes += sizeof(uint32_t) + entry.full_path.size() * sizeof(wchar_t);
            // Keep a complete view or the normal Shell fallback, never a truncated list.
            if (bytes > kMaxImageOpenContextBytes || context.paths.size() == max_ipc_array_items)
                return ImageOpenContext{};
            contains_target |= pulse::path::EqualInsensitive(entry.full_path, path);
            context.paths.push_back(entry.full_path);
        }
        if (!contains_target) return ImageOpenContext{};
        return context;
    });
}

HANDLE g_shell_watch_stop = nullptr;
HANDLE g_shell_watch_thread = nullptr;

app::CommandContext BuildCommandContext(AppState& s) {
    app::CommandContext context;
    FillPaneToolsCommandContext(s, context);
    context.terminal_panel_open = s.showTerminalPanel;
    context.details_panel_open = s.showDetailsPanel && !s.showTerminalPanel;
    const auto* tab = ActiveTab(s);
    context.can_undo = s.ops.CanUndo();
    context.can_view = tab != nullptr;
    if (!tab) return context;
    context.selected_count = tab->SelectedCount();
    if (fs::IsShellNamespacePath(tab->current_path) && !fs::IsLibraryPath(tab->current_path)) for (const int index : tab->SelectedIndices()) {
        if (index >= 0 && static_cast<size_t>(index) < tab->EntryCount() &&
            fs::IsShellItemEntry(tab->EntryAt(static_cast<size_t>(index)))) context.shell_selection = true;
    }
    context.can_group_selection = CanGroupSelection(tab);
    context.can_dissolve_selection = CanDissolveSelection(tab);
    context.archive_view = IsArchiveView(tab->current_path);
    context.recycle_selection = IsRecycleTab(tab) && context.selected_count > 0;
    context.read_only = tab->net_readonly;
    context.filesystem_folder = !tab->current_path.empty() &&
        !fs::IsVirtualPath(tab->current_path) && !context.archive_view;
    context.has_entries = tab->EntryCount() > 0;
    if ((context.filesystem_folder || fs::IsLibraryPath(tab->current_path)) && tab->snapshot && !tab->content_results) {
        // Ordinary folder snapshots contain filesystem children; retain the
        // cached selection summary when the toolbar rebuilds every frame.
        context.selection_filesystem = context.selected_count > 0;
        context.selection_has_drive_root = tab->SnapshotSelectionHasDriveRoot();
    } else {
        const auto paths = SelectedFullPaths(*tab);
        context.selection_filesystem = !IsRecycleTab(tab) && context.selected_count > 0 &&
            paths.size() == static_cast<size_t>(context.selected_count) &&
            std::all_of(paths.begin(), paths.end(), [](const auto& path) {
                return !path.empty() && !fs::IsVirtualPath(path) && !IsArchiveView(path);
            });
        context.selection_has_drive_root = std::any_of(paths.begin(), paths.end(), path::IsDriveRootPath);
    }
    if (app::HasDeviceSelection(*tab)) {
        context.device_selection = true;
        context.selection_filesystem = !app::DeviceSelectedIds(*tab).empty();
        context.selection_has_drive_root = false;
        if (context.selection_filesystem && app::IsDeviceTab(tab)) {
            uint8_t actions = fs::DeviceCut | fs::DeviceDelete | fs::DeviceRename;
            for (const int index : tab->SelectedIndices()) actions &= tab->EntryAt(static_cast<size_t>(index)).device_actions;
            context.device_cut = (actions & fs::DeviceCut) != 0;
            context.device_delete = (actions & fs::DeviceDelete) != 0;
            context.device_rename = (actions & fs::DeviceRename) != 0;
        }
    }
    if (app::IsDeviceTab(tab)) {
        context.filesystem_folder = app::DeviceRegistry::Instance().FolderWritable(tab->current_path);
        context.read_only = !context.filesystem_folder;
    }
    context.can_paste = CanPasteIntoCurrent(s, false);
    if (fs::IsShellNamespacePath(tab->current_path)) {
        context.filesystem_folder = false;
        context.can_paste = false;
    }
    context.has_target = s.targetPane && s.targetPane != s.pane;
    if (context.has_target) {
        const auto* target = s.targetPane->ActiveTab();
        context.target_writable = target && !target->current_path.empty() &&
            !fs::IsVirtualPath(target->current_path) && !IsArchiveView(target->current_path) &&
            !target->net_readonly;
    }
    const auto pin_path = PinCandidate(s);
    context.can_pin_workspace = !pin_path.empty() && !fs::IsVirtualPath(pin_path) && !IsArchiveView(pin_path);
    context.terminal_available = !app::TerminalMenuPath(*tab, tab->SelectedCount() == 0).empty();
    context.copy_path_available = context.selected_count > 0
        ? context.selection_filesystem : context.filesystem_folder;
    return context;
}

namespace {
void SetMenuToggleRect(AppState& s, const D2D1_RECT_F& bounds) {
    RECT rect{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top),
        static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
    MapWindowPoints(s.hwnd, nullptr, reinterpret_cast<POINT*>(&rect), 2);
    s.menu->SetToggleRect(rect);
}

std::wstring TagLabel(l10n::StringId id, const std::wstring& name, size_t count = 0) {
    const auto& pattern = l10n::Get(id);
    const int length = _scwprintf(pattern.c_str(), name.c_str(), count);
    if (length < 0) return {};
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    swprintf_s(text.data(), text.size(), pattern.c_str(), name.c_str(), count);
    text.resize(static_cast<size_t>(length));
    return text;
}
} // namespace

bool EnsureMenu(AppState& s) {
    if (!s.menu) {
        s.menu = std::make_unique<ui::FluentMenu>();
        if (!s.menu->Create(s.hwnd, &s.compositor, s.scale)) {
            s.menu.reset();
            return false;
        }
    }
    s.menu->SetTheme(s.darkMode, s.accentColor);
    return true;
}

void CopySelectedPath(AppState& s) {
    if(DeferContentSelection(s,[=](AppState& v){CopySelectedPath(v);})) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    std::vector<std::wstring> paths = SelectedFullPaths(*tab);
    if (paths.empty()) return;
    std::wstring text;
    for (size_t i = 0; i < paths.size(); ++i) {
        if (i) text += L"\r\n";
        text += ClipboardPath(paths[i]);
    }
    ops::WriteClipboardText(text);
}

bool HandleCopyPathMenuCommand(int command, std::span<const app::CopyPathTarget> targets, HWND owner) {
    if (command < app::CmdCopyFullPath || command > app::CmdCopyFileExtension) return false;
    ops::WriteClipboardText(app::CopyPathMenuText(command, targets), owner);
    return true;
}

static COLORREF DialogAccent(const AppState& s) {
    const auto channel = [](float value) {
        return static_cast<int>(std::clamp(value, 0.0f, 1.0f) * 255.0f);
    };
    return RGB(channel(s.accentColor.r), channel(s.accentColor.g), channel(s.accentColor.b));
}

static bool CheckNameTarget(AppState& s, const ops::NameInput& input, ops::ClipboardContent content = {}) {
    using I = l10n::StringId;
    if (s.exit_requested || !IsWindow(s.hwnd)) return false;
    const auto* tab = ActiveTab(s);
    if (!tab || tab->network_identity != input.origin || tab->navigation_revision != input.navigation ||
        tab->current_path != input.location || tab->net_readonly) {
        s.notification_toast.ShowError(s.hwnd, l10n::Get(I::OperationFailedMessage),
            l10n::Pick(L"位置已更改，请返回原位置后重新操作。", L"The location changed. Return to the original location and try again."));
        return false;
    }
    if (content.kind != ops::ClipboardContentKind::None && GetClipboardSequenceNumber() != content.sequence) {
        s.notification_toast.ShowError(s.hwnd, l10n::Get(I::PasteAsFileFailed), l10n::Get(I::ClipboardChanged));
        return false;
    }
    return true;
}

static bool CanDispatchNewItem(AppState& s, int command, const ops::NameInput& origin) {
    if (command != app::CmdNewFolder && command != app::CmdNewTextFile && command != app::CmdNewFile) return true;
    return CheckNameTarget(s, origin);
}

static std::wstring EditRenameInput(AppState& s, const ops::NameInput& input,
                                    std::function<bool()> still_valid = {}) {
    if (!CheckNameTarget(s, input) || (still_valid && !still_valid())) return {};
    auto name = app::PromptRenameRetry(s.hwnd, input.text, input.directory, s.darkMode, DialogAccent(s), still_valid);
    if (name.empty() || !CheckNameTarget(s, input) || (still_valid && !still_valid())) return {};
    return name;
}

std::wstring EditConflictingName(AppState& s, const ops::ConflictItemInfo& conflict) {
    if (!conflict.rename || !conflict.name_input) return {};
    return EditRenameInput(s, *conflict.name_input, conflict.still_valid);
}

static void PromptCreateItem(AppState& s, ops::NameInput input, ops::ClipboardContent content = {}) {
    using I = l10n::StringId;
    if (!CheckNameTarget(s, input, content)) return;
    const bool paste = content.kind != ops::ClipboardContentKind::None;
    std::wstring name;
    if (paste) {
        name = app::PromptPasteFileName(s.hwnd, content.kind, s.darkMode, DialogAccent(s), &input.text);
        if (name.empty()) return;
    } else {
        const auto title = input.directory ? I::NewFolder : input.text_document ? I::NewTextDocument : I::NewFile;
        if (!app::PromptNewItemName(s.hwnd, l10n::Get(title), s.darkMode, DialogAccent(s), input.text,
                input.text_document ? ui::kNewTextDocumentNameLimit : 255, input.text, input.directory)) return;
        name = input.text;
        if (input.text_document && name.find(L'.') == std::wstring::npos) name += L".txt";
    }
    if (!CheckNameTarget(s, input, content)) return;
    if (fs::IsDevicePath(input.location)) {
        app::QueueDeviceOperation(s, L"newfolder", {app::DeviceRegistry::Instance().FolderShellId(input.location)}, name);
        return;
    }
    ops::OpRequest request;
    request.type = paste ? ops::OpType::PasteAsFile : input.directory ? ops::OpType::CreateFolder : ops::OpType::CreateTextFile;
    request.clipboard_content = content;
    request.sources.push_back(input.location + (input.location.ends_with(L'\\') ? L"" : L"\\") + name);
    request.name_input = std::make_shared<ops::NameInput>(std::move(input));
    if (!s.ops.Submit(std::move(request)))
        s.notification_toast.ShowError(s.hwnd, l10n::Get(paste ? I::PasteAsFileFailed : I::New), l10n::Get(I::OperationFailedMessage));
}

void RetryItemName(AppState& s, ops::OpRequest request) {
    if (!request.name_input || !request.name_input->retry_anchor.Valid()) return;
    if (ops::IsCreateOperation(request.type)) {
        PromptCreateItem(s, *request.name_input, request.clipboard_content);
    } else if (request.type == ops::OpType::Rename) {
        auto input = std::make_shared<ops::NameInput>(*request.name_input);
        const auto name = EditRenameInput(s, *input);
        if (name.empty()) return;
        input->text = request.new_name = name;
        request.name_input = std::move(input);
        if (!s.ops.Submit(std::move(request)))
            s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::CannotRename),
                                           l10n::Get(l10n::StringId::OperationFailedMessage));
    }
}

void CreateNewItem(AppState& s, bool folder, bool arbitrary_file) {
    const auto* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || IsArchiveView(tab->current_path) ||
        (fs::IsVirtualPath(tab->current_path) && !app::IsDeviceTab(tab)) || tab->net_readonly) return;
    if (app::IsDeviceTab(tab) && !folder) return;
    PromptCreateItem(s, {tab->network_identity, tab->navigation_revision, tab->current_path, {},
                         !folder && !arbitrary_file, folder});
}

void QueueTagAds(AppState& s, std::vector<app::TagAdsUpdate> updates) {
    const HWND notify = s.hwnd;
    const auto network_location = l10n::Get(l10n::StringId::TagNetworkLocation);
    const auto this_location = l10n::Get(l10n::StringId::TagThisLocation);
    auto failed = std::make_shared<std::vector<std::wstring>>();
    s.worker.EnqueueIo([updates = std::move(updates), failed, network_location, this_location] {
        for (const auto& update : updates) {
            if (app::WriteTagAdsV2(update.path, update.tags)) continue;
            wchar_t volume[MAX_PATH]{};
            if (GetVolumePathNameW(update.path.c_str(), volume, ARRAYSIZE(volume)))
                failed->push_back(ClipboardPath(volume));
            else if (fs::IsUncPath(update.path))
                failed->push_back(network_location);
            else
                failed->push_back(this_location);
        }
    }, [notify, failed] {
        if (failed->empty() || !notify) return;
        auto payload = std::make_unique<std::vector<std::wstring>>(std::move(*failed));
        if (PostMessageW(notify, WM_TAG_ADS_WARNING, 0, reinterpret_cast<LPARAM>(payload.get())))
            payload.release();
    });
}

std::vector<app::TagAdsUpdate> BuildTagAdsUpdates(
        const app::PlacesCatalog& places, const std::vector<std::wstring>& paths,
        bool include_descendants) {
    std::vector<app::TagAdsUpdate> updates;
    std::unordered_set<std::wstring> seen;
    std::vector<std::wstring> candidates = paths;
    if (include_descendants) {
        auto below = [](const std::wstring& candidate, const std::wstring& root) {
            if (_wcsicmp(candidate.c_str(), root.c_str()) == 0) return true;
            if (candidate.size() <= root.size() ||
                _wcsnicmp(candidate.c_str(), root.c_str(), root.size()) != 0) return false;
            return root.ends_with(L"\\") || candidate[root.size()] == L'\\' ||
                   candidate[root.size()] == L'/';
        };
        for (const auto& tag : places.tags) {
            for (const auto& assigned : tag.paths) {
                if (std::any_of(paths.begin(), paths.end(),
                                [&](const std::wstring& root) { return below(assigned, root); })) {
                    candidates.push_back(assigned);
                }
            }
        }
    }
    updates.reserve(candidates.size());
    for (const auto& path : candidates) {
        const std::wstring key = TagDiscoveryKey(path);
        if (key.empty() || !seen.insert(key).second) continue;
        app::TagAdsUpdate update;
        update.path = path;
        for (int index : places.TagsForPath(path)) {
            if (index < 0 || index >= static_cast<int>(places.tags.size())) continue;
            const auto& tag = places.tags[static_cast<size_t>(index)];
            update.tag_names.push_back(tag.name);
            update.tags.push_back({ tag.id, tag.name, tag.rgb });
        }
        updates.push_back(std::move(update));
    }
    return updates;
}

bool ToggleTagForSelection(AppState& s, const app::TagId& tag_id,
                                  const std::vector<std::wstring>& paths) {
    if (tag_id.empty() || paths.empty()) return false;
    const bool add = s.places.GetSelectionState(tag_id, paths) != app::TagSelectionState::All;
    std::vector<app::TagAdsUpdate> updates;
    if (!s.places.SetTagsBatch(tag_id, paths, add, &updates)) return false;
    QueueTagAds(s, std::move(updates));
    InvalidateRect(s.hwnd, nullptr, FALSE);
    return true;
}

// Finder-style tag colors: the seven defaults plus any custom colors the
// user added through the color dialog (persisted in app prefs, shown last).
std::vector<uint32_t>& TagColorPalette(AppState& s) {
    static std::vector<uint32_t> palette;
    if (palette.empty()) {
        palette = { 0xEF4444, 0xF59E0B, 0xEAB308, 0x22C55E, 0x3B82F6, 0xA855F7,
                    0x94A3B8 };
        for (uint32_t c : s.appPrefs.custom_tag_colors) {
            if (std::find(palette.begin(), palette.end(), c) == palette.end())
                palette.push_back(c);
        }
    }
    return palette;
}

void AppendCustomTagColor(AppState& s, uint32_t rgb) {
    std::vector<uint32_t>& palette = TagColorPalette(s);
    if (std::find(palette.begin(), palette.end(), rgb) != palette.end()) return;
    palette.push_back(rgb);
    s.appPrefs.custom_tag_colors.push_back(rgb);
    s.appPrefs.ScheduleSave(GetTickCount64());
}

void ShowTagPicker(AppState& s, POINT screen_pt) {
    if(DeferContentSelection(s,[=](AppState& v){ShowTagPicker(v,screen_pt);})) return;
    if (!EnsureMenu(s)) return;
    const std::vector<std::wstring> paths = ActiveTab(s)
        ? SelectedFullPaths(*ActiveTab(s)) : std::vector<std::wstring>{};
    constexpr int kTagPickerBase = 20000;
    constexpr int kCreateTag = 29999;
    auto rebuild = [&s, &paths](const std::wstring& query) {
        std::vector<ui::FluentMenuItem> items;
        std::wstring needle = query;
        for (auto& c : needle) c = static_cast<wchar_t>(std::towlower(c));
        bool exact = false;
        for (int i = 0; i < static_cast<int>(s.places.tags.size()); ++i) {
            const auto& tag = s.places.tags[static_cast<size_t>(i)];
            std::wstring lower = tag.name;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            if (!needle.empty() && lower.find(needle) == std::wstring::npos) continue;
            exact = exact || (!needle.empty() && lower == needle);
            ui::FluentMenuItem item;
            item.command = kTagPickerBase + i;
            item.text = tag.name;
            item.enabled = s.places.CanEditTags();
            item.has_swatch = true;
            item.swatch_color = ui::HexColor(tag.rgb);
            const auto state = s.places.GetSelectionState(tag.id, paths);
            item.checked = state == app::TagSelectionState::All;
            item.mixed = state == app::TagSelectionState::Mixed;
            items.push_back(std::move(item));
        }
        if (!needle.empty() && !exact) {
            ui::FluentMenuItem create;
            create.command = kCreateTag;
            create.text = TagLabel(l10n::StringId::TagCreateFormat, query);
            create.enabled = s.places.CanEditTags();
            create.glyph = L"\xE710";
            if (!items.empty()) items.back().separator_after = true;
            items.push_back(std::move(create));
        }
        return items;
    };
    for (;;) {
        s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TagSearchHint));
        s.menu->SetFilterMinWidth(300.0f);
        int command = s.menu->TrackPopup(screen_pt, rebuild(L""), rebuild);
        const std::wstring query = s.menu->LastFilterQuery();
        if (command == app::CmdNone) {
            // Enter with no highlighted row commits the typed name: toggle an
            // exact match, otherwise fall through to the create branch.
            if (!s.menu->LastFilterCommitted() || query.empty()) break;
            command = kCreateTag;
            std::wstring lower = query;
            for (auto& c : lower) c = static_cast<wchar_t>(std::towlower(c));
            for (int i = 0; i < static_cast<int>(s.places.tags.size()); ++i) {
                std::wstring name = s.places.tags[static_cast<size_t>(i)].name;
                for (auto& c : name) c = static_cast<wchar_t>(std::towlower(c));
                if (name == lower) { command = kTagPickerBase + i; break; }
            }
        }

        app::TagId tag_id;
        if (command == kCreateTag) {
            const std::vector<uint32_t>& palette = TagColorPalette(s);
            tag_id = s.places.CreateTag(query,
                palette[s.places.tags.size() % palette.size()]);
        } else if (command >= kTagPickerBase &&
                   command < kTagPickerBase + static_cast<int>(s.places.tags.size())) {
            tag_id = s.places.tags[static_cast<size_t>(command - kTagPickerBase)].id;
        }
        if (!tag_id.empty()) ToggleTagForSelection(s, tag_id, paths);
        else if (command == kCreateTag) MessageBeep(MB_ICONWARNING);
    }
    s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TabMenuSearch));
}

void ShowCreateTagPicker(AppState& s, POINT screen_pt) {
    if (!s.places.CanEditTags()) { MessageBeep(MB_ICONWARNING); return; }
    if (!EnsureMenu(s)) return;
    constexpr int kCreateTag = 29999;
    constexpr int kColorStrip = 30050;
    constexpr int kColorBase = 30060;
    constexpr int kCustomColor = 30051;
    uint32_t selected_rgb = TagColorPalette(s)[0];
    auto rebuild = [&](const std::wstring& query) {
        const std::vector<uint32_t>& palette = TagColorPalette(s);
        ui::FluentMenuItem colors;
        colors.command = kColorStrip;
        colors.separator_after = true;
        colors.quick_swatches.reserve(palette.size());
        for (int i = 0; i < static_cast<int>(palette.size()); ++i) {
            ui::FluentMenuSwatch swatch;
            swatch.command = kColorBase + i;
            swatch.color = ui::HexColor(palette[static_cast<size_t>(i)]);
            swatch.checked = selected_rgb == palette[static_cast<size_t>(i)];
            colors.quick_swatches.push_back(std::move(swatch));
        }
        std::vector<ui::FluentMenuItem> items;
        items.push_back(std::move(colors));
        ui::FluentMenuItem create;
        create.command = kCreateTag;
        create.text = query.empty() ? l10n::Get(l10n::StringId::TagNameHint)
                                    : TagLabel(l10n::StringId::TagCreateFormat, query);
        create.glyph = L"\xE710";
        create.enabled = !query.empty();
        items.push_back(std::move(create));
        ui::FluentMenuItem custom;
        custom.command = kCustomColor;
        custom.text = l10n::Get(l10n::StringId::CustomColor);
        custom.has_swatch = true;
        custom.swatch_color = ui::HexColor(selected_rgb);
        custom.separator_after = true;
        items.push_back(std::move(custom));
        return items;
    };
    std::wstring name;
    for (;;) {
        s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TagNewHint));
        s.menu->SetFilterMinWidth(300.0f);
        s.menu->SetInitialFilterText(name);
        const int command = s.menu->TrackPopup(screen_pt, rebuild(name), rebuild);
        name = s.menu->LastFilterQuery();
        if (command >= kColorBase && command < kColorBase +
            static_cast<int>(TagColorPalette(s).size())) {
            selected_rgb = TagColorPalette(s)[static_cast<size_t>(command - kColorBase)];
            continue;
        }
        if (command == kCustomColor) {
            uint32_t picked = selected_rgb;
            if (ui::ColorPickerPopup::Pick(s.hwnd, &s.compositor, s.menu.get(), s.scale,
                                           screen_pt, picked, s.darkMode, picked)) {
                selected_rgb = picked;
                // Accepted custom colors join the swatch strip (last dot).
                AppendCustomTagColor(s, picked);
            }
            continue;
        }
        if ((command == kCreateTag ||
             (command == app::CmdNone && s.menu->LastFilterCommitted())) && !name.empty()) {
            if (s.places.CreateTag(name, selected_rgb).empty()) MessageBeep(MB_ICONWARNING);
        }
        break;
    }
    s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TabMenuSearch));
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowTagSidebarMenu(AppState& s, const app::TagId& tag_id, POINT screen_pt) {
    if (!EnsureMenu(s)) return;
    const app::ColorTag* tag = s.places.FindTag(tag_id);
    if (!tag) return;
    // Modal menus dispatch ADS discovery, which can reallocate the tag vector.
    const std::wstring tag_name = tag->name;
    const uint32_t tag_rgb = tag->rgb;
    constexpr int kRename = 31000;
    constexpr int kColorBase = 31100;
    constexpr int kDelete = 31001;
    const std::vector<uint32_t>& palette = TagColorPalette(s);
    std::vector<ui::FluentMenuItem> items;
    ui::FluentMenuItem rename;
    rename.command = kRename;
    rename.text = l10n::Get(l10n::StringId::TagRename);
    rename.enabled = s.places.CanEditTags();
    rename.glyph = L"\xE8AC";
    items.push_back(std::move(rename));
    for (int i = 0; i < static_cast<int>(palette.size()); ++i) {
        const uint32_t rgb = palette[static_cast<size_t>(i)];
        ui::FluentMenuItem color;
        color.command = kColorBase + i;
        color.enabled = s.places.CanEditTags();
        if (i < 7) {
            constexpr l10n::StringId colors[] = {
                l10n::StringId::ColorRed, l10n::StringId::ColorOrange,
                l10n::StringId::ColorYellow, l10n::StringId::ColorGreen,
                l10n::StringId::ColorBlue, l10n::StringId::ColorPurple,
                l10n::StringId::ColorGray
            };
            color.text = l10n::Get(colors[i]);
        } else {
            wchar_t hex[8]{};
            swprintf_s(hex, L"#%06X", rgb);
            color.text = hex;
        }
        color.has_swatch = true;
        color.swatch_color = ui::HexColor(rgb);
        color.checked = tag_rgb == rgb;
        items.push_back(std::move(color));
    }
    items.back().separator_after = true;
    ui::FluentMenuItem remove;
    remove.command = kDelete;
    remove.text = l10n::Get(l10n::StringId::TagDelete);
    remove.enabled = s.places.CanEditTags();
    remove.glyph = L"\xE74D";
    items.push_back(std::move(remove));
    const int command = s.menu->TrackPopup(screen_pt, std::move(items));
    if (command == kRename) {
        constexpr int kApplyRename = 31300;
        auto rebuild = [](const std::wstring& query) {
            ui::FluentMenuItem item;
            item.command = kApplyRename;
            item.text = query.empty() ? l10n::Get(l10n::StringId::TagRenameHint)
                                      : TagLabel(l10n::StringId::TagRenameFormat, query);
            item.glyph = L"\xE8AC";
            item.enabled = !query.empty();
            return std::vector<ui::FluentMenuItem>{ std::move(item) };
        };
        s.menu->SetFilterPlaceholder(tag_name);
        s.menu->SetFilterMinWidth(300.0f);
        const int apply = s.menu->TrackPopup(screen_pt, rebuild(L""), rebuild);
        const std::wstring name = s.menu->LastFilterQuery();
        s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TabMenuSearch));
        // Enter without highlighting the row also confirms the typed name.
        if (apply == kApplyRename ||
            (apply == app::CmdNone && s.menu->LastFilterCommitted())) {
            const std::vector<std::wstring> affected = s.places.PathsForTag(tag_id);
            if (s.places.RenameTag(tag_id, name))
                QueueTagAds(s, BuildTagAdsUpdates(s.places, affected));
        }
    } else if (command >= kColorBase && command < kColorBase + static_cast<int>(palette.size())) {
        const std::vector<std::wstring> affected = s.places.PathsForTag(tag_id);
        if (s.places.SetTagColor(tag_id, palette[static_cast<size_t>(command - kColorBase)]))
            QueueTagAds(s, BuildTagAdsUpdates(s.places, affected));
    } else if (command == kDelete) {
        const size_t count = s.places.PathsForTag(tag_id).size();
        ui::ConfirmDialogSpec confirm;
        confirm.title = l10n::Get(l10n::StringId::TagDelete);
        confirm.confirm_text = l10n::Get(l10n::StringId::Delete);
        confirm.cancel_text = l10n::Get(l10n::StringId::Cancel);
        confirm.danger = true;
        confirm.message = count == 0
            ? TagLabel(l10n::StringId::TagDeleteConfirmFormat, tag_name)
            : TagLabel(l10n::StringId::TagDeleteUsedFormat, tag_name, count);
        if (ui::ShowConfirmDialog(s.hwnd, confirm, s.darkMode, s.accentColor)) {
            std::vector<app::TagAdsUpdate> updates;
            s.places.DeleteTag(tag_id, &updates);
            QueueTagAds(s, std::move(updates));
        }
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

static void ShowDirectorySyncDropdown(AppState& s) {
    const auto context = BuildCommandContext(s);
    if (!context.can_sync_directories || !EnsureMenu(s)) return;
    const float width = static_cast<float>(s.compositor.Width());
    const float left = s.renderer.EffectiveSidebarWidth(width);
    const auto layout = ui::MakeToolbarLayout(width, s.scale, s.renderer.ToolbarTop(),
        s.renderer.Margin(), s.renderer.NewButtonWidthPx(width - left < 600 * s.scale), left,
        s.pane ? s.pane->filter_expand : 0.0f, false, 0.0f, s.appPrefs.toolbar_order);
    const auto button = std::find_if(layout.placed_commands.begin(), layout.placed_commands.end(),
        [](const auto& placement) { return placement.command == app::CmdDirectorySync; });
    const auto bounds = button == layout.placed_commands.end() ? layout.overflow : button->bounds;
    POINT anchor{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.bottom)};
    ClientToScreen(s.hwnd, &anchor);
    SetMenuToggleRect(s, bounds);
    const int command = s.menu->TrackToolbarPopup(anchor, app::BuildDirectorySyncMenu(context));
    if (command != app::CmdNone) DispatchMenuCommand(s, command);
}

static std::wstring SelectedShortcutTarget(const app::Tab* tab) {
    if (!tab || tab->SelectedCount() != 1 || tab->selected_index < 0 ||
        static_cast<size_t>(tab->selected_index) >= tab->EntryCount()) return {};
    return tab->EntryAt(static_cast<size_t>(tab->selected_index)).link_target;
}

static std::optional<app::FileGroupsMenuState> FileGroupCollapseState(AppState& s) {
    if (!s.pane) return std::nullopt;
    ui::PaneViewModel pane;
    FillAppPaneViewModel(s, pane, *s.pane);
    if (!pane.date_groups || pane.date_groups->empty()) return std::nullopt;
    using State = app::FileGroupsMenuState;
    if (!pane.file_group_positions || !pane.file_group_positions->any_collapsed) return State::Expanded;
    return pane.file_group_positions->any_expanded ? State::Mixed : State::Collapsed;
}

static void SetFileGroupExpansion(AppState& s, int group, std::optional<bool> collapse) {
    if (!s.pane) return;
    auto* tab = ActiveTab(s);
    ui::PaneViewModel pane;
    FillAppPaneViewModel(s, pane, *s.pane);
    if (!tab || !pane.date_groups || pane.date_groups->empty() ||
        (group >= 0 && static_cast<size_t>(group) >= pane.date_groups->size())) return;
    const auto* positions = pane.file_group_positions.get();
    const bool closing = collapse ? *collapse : !positions || !positions->groups[group].collapsed;
    if (group < 0 && (closing ? positions && !positions->any_expanded : !positions || !positions->any_collapsed))
        return;
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    tab->file_groups.Set(pane.date_groups, group, closing, ui::AnimationTimeMs(),
        s.renderer.MotionEnabled() && !s.shot_high_contrast && !ui::IsHighContrast());
    if (closing && group < 0) tab->ClearSelection();
    else if (closing) tab->PruneFileGroupSelection();
    CancelScrollAnimation(s);
    tab->scroll_y = s.scrollTargetY = std::min(tab->scroll_y, MaxScrollForActivePane(s));
    s.hitTestVmValid = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ToggleFileGroup(AppState& s, int group) {
    if (group >= 0) SetFileGroupExpansion(s, group, std::nullopt);
}

static std::optional<ui::ViewMode> ViewModeCommand(int command) {
    if (command >= app::CmdViewBase && command < app::CmdViewBase + 8)
        return ui::ViewModeFromIndex(command - app::CmdViewBase);
    if (command >= app::CmdPhotoViewBase && command < app::CmdPhotoViewBase + 4)
        return ui::ViewModeFromIndex(ui::ViewModeIndex(ui::ViewMode::PhotosSmall) + command - app::CmdPhotoViewBase);
    return std::nullopt;
}

void DispatchMenuCommand(AppState& s, int cmd) {
    switch (cmd) {
    case app::CmdNewWindow: {
        const auto* tab = ActiveTab(s);
        ResolvedOpenTarget target;
        target.folder = tab && !IsSettingsTab(tab) ? tab->current_path : app::MakeHomePath();
        target.this_pc = target.folder.empty();
        PostOpenFolderInNewWindow(s, target);
        return;
    }
    case app::CmdNewTab: NewTab(s, NewTabPath(s)); return;
    case app::CmdTabClose: CloseActiveTab(s); return;
    case app::CmdBack: GoBack(s); return;
    default: break;
    }
    if (cmd >= app::kToolbarProgramCommandFirst && cmd < app::kToolbarProgramCommandEnd) {
        if (const auto* program = app::FindToolbarProgram(s.appPrefs.toolbar_programs, cmd)) {
            const auto* tab = ActiveTab(s);
            const auto directory = tab && !fs::IsVirtualPath(tab->current_path) && !IsArchiveView(tab->current_path)
                ? ClipboardPath(tab->current_path) : std::wstring{};
            s.ops.LaunchProgram(program->path, directory);
        }
        return;
    }
    if (const auto* tab = ActiveTab(s); tab && BuildCommandContext(s).shell_selection) {
        if (cmd == app::CmdProperties) {
            std::vector<std::wstring> ids;
            for (const int index : tab->SelectedIndices()) {
                const auto row = tab->EntryAt(static_cast<size_t>(index));
                if (!row.shell_id.empty()) ids.push_back(row.shell_id);
            }
            app::QueueDeviceOperation(s, L"properties", std::move(ids));
            return;
        }
        if (cmd == app::CmdCut || cmd == app::CmdCopy || cmd == app::CmdDelete ||
            cmd == app::CmdDeletePermanently || cmd == app::CmdRename ||
            cmd == app::CmdBatchRename || cmd == app::CmdCopyPath || cmd == app::CmdOpenPath ||
            cmd == app::CmdCopyToTarget || cmd == app::CmdMoveToTarget) return;
    }
    if (HandleCloudCommand(s, cmd)) return;
    if (const auto* tab = ActiveTab(s); tab && app::HasDeviceSelection(*tab)) {
        if (cmd == app::CmdProperties) {
            app::QueueDeviceOperation(s, L"properties", app::DeviceSelectedIds(*tab)); return;
        }
        if (cmd == app::CmdBatchRename || cmd == app::CmdCopyPath || cmd == app::CmdOpenPath ||
            cmd == app::CmdOpenTerminal || cmd == app::CmdCopyToTarget || cmd == app::CmdMoveToTarget) return;
    }
    const bool needs_files=cmd==app::CmdProperties || cmd==app::CmdOpenPath || cmd==app::CmdOpenInNewTab ||
        cmd==app::CmdRename || cmd==app::CmdDisplayAlias || cmd==app::CmdOpenTerminal;
    if(needs_files && DeferContentSelection(s,[cmd](AppState& v){DispatchMenuCommand(v,cmd);},
        cmd == app::CmdOpenTerminal)) return;
    if (const auto mode = ViewModeCommand(cmd)) {
        SetViewMode(s, *mode);
        return;
    }
    switch (cmd) {
    case app::CmdFlatView: ToggleFlatView(s); return;
    case app::CmdNewMenu: ShowNewDropdown(s); return;
    case app::CmdSplitMenu: ShowSplitDropdown(s); return;
    case app::CmdLinkedBrowsing: ToggleLinkedBrowsing(s); return;
    case app::CmdCompareMetadata:
    case app::CmdCompareContent:
    case app::CmdCompareDifferencesOnly:
    case app::CmdCompareSelect:
    case app::CmdCompareClear: RunPaneComparisonCommand(s, cmd); return;
    case app::CmdDirectorySync: ShowDirectorySyncDropdown(s); return;
    case app::CmdSyncLeftToRight: BeginDirectorySync(s, fs::DirectorySyncMode::LeftToRight); return;
    case app::CmdSyncRightToLeft: BeginDirectorySync(s, fs::DirectorySyncMode::RightToLeft); return;
    case app::CmdSyncNewerBothWays: BeginDirectorySync(s, fs::DirectorySyncMode::NewerBothWays); return;
    case app::CmdCustomizeCommands: ShowCommandCustomization(s); return;
    case app::CmdPathAliases: ShowPathAliases(s); return;
    case app::CmdDisplayAlias:
        if (app::IsCommandEnabled(cmd, BuildCommandContext(s))) {
            const auto paths = SelectedFullPaths(*ActiveTab(s));
            if (paths.size() == 1) EditDisplayAlias(s, paths.front());
        }
        return;
    case app::CmdSetPathAlias:
        if (const auto* tab = ActiveTab(s)) SetPathAlias(s, tab->current_path);
        return;
    case app::CmdLibraries: NavigateTo(s, fs::kLibrariesPath); return;
    case app::CmdControlPanel: NavigateTo(s, fs::kControlPanelPath); return;
    case app::CmdApplications: NavigateTo(s, fs::kApplicationsPath); return;
    case app::CmdOperationCenter: ToggleOperationCenter(s); break;
    case app::CmdGroupAuto:
    case app::CmdGroupNone:
    case app::CmdGroupDate:
    case app::CmdGroupType:
    case app::CmdGroupSize:
        if (const auto* tab = ActiveTab(s)) {
            constexpr ui::GroupMode modes[] = {ui::GroupMode::Auto, ui::GroupMode::None,
                ui::GroupMode::DateModified, ui::GroupMode::Type, ui::GroupMode::Size};
            SetGroup(s, modes[cmd - app::CmdGroupAuto], tab->group_direction);
        }
        break;
    case app::CmdGroupAscending:
    case app::CmdGroupDescending:
        if (const auto* tab = ActiveTab(s); tab && tab->group_mode != ui::GroupMode::Auto &&
            tab->group_mode != ui::GroupMode::None)
            SetGroup(s, tab->group_mode, cmd == app::CmdGroupAscending
                ? ui::SortDirection::Asc : ui::SortDirection::Desc);
        break;
    case app::CmdExpandFileGroups:
    case app::CmdCollapseFileGroups:
        SetFileGroupExpansion(s, -1, cmd == app::CmdCollapseFileGroups);
        break;
    case app::CmdExtract: ExtractArchiveSelection(s, false); return;
    case app::CmdExtractAll: ExtractArchiveSelection(s, true); return;
    case app::CmdArchiveAdd:
    case app::CmdArchiveDelete:
    case app::CmdArchiveOpen:
    case app::CmdArchiveExtract:
    case app::CmdArchiveExtractHere:
    case app::CmdArchiveExtractFolder:
    case app::CmdArchiveTest:
    case app::CmdArchiveCreateZip:
    case app::CmdArchiveCreate7z:
    case app::CmdArchiveAdvanced:
    case app::CmdArchiveSha256:
    case app::CmdArchiveCrc32: RunArchiveCommand(s, cmd); return;
    case app::CmdRefresh:
        if (const auto* tab = ActiveTab(s)) {
            s.store.MarkDirty(tab->current_path);
            RefreshActiveTab(s);
        }
        break;
    case app::CmdFolderProperties:
        if (const auto* tab = ActiveTab(s); tab && !tab->current_path.empty() &&
            !fs::IsVirtualPath(tab->current_path))
            s.ops.ShowProperties(ClipboardPath(tab->current_path));
        break;
    case app::CmdSortName:
    case app::CmdSortModified:
    case app::CmdSortType:
    case app::CmdSortSize:
    case app::CmdSortPath:
        if (const auto* tab = ActiveTab(s)) {
            constexpr ui::SortColumn columns[] = { ui::SortColumn::Name, ui::SortColumn::Mtime,
                ui::SortColumn::Type, ui::SortColumn::Size, ui::SortColumn::Path };
            SetSort(s, columns[cmd - app::CmdSortName], tab->sort_direction);
        }
        break;
    case app::CmdSortAscending:
    case app::CmdSortDescending:
        if (const auto* tab = ActiveTab(s))
            SetSort(s, tab->sort_column, cmd == app::CmdSortAscending
                ? ui::SortDirection::Asc : ui::SortDirection::Desc, tab->secondary_sort);
        break;
    case app::CmdFolderSortTop:
    case app::CmdFolderSortFollow:
    case app::CmdFolderSortMixed:
        s.settings.FolderSort(cmd - app::CmdFolderSortTop);
        break;
    case app::CmdOpen: OpenSelected(s); break;
    case app::CmdSelectTextCompare:
    case app::CmdCompareSelectedText: {
        const auto* tab = ActiveTab(s);
        if (!s.appPrefs.text_compare_enabled || !tab) break;
        const auto path = app::TextCompareMenuPath(*tab);
        if (path.empty()) break;
        if (cmd == app::CmdSelectTextCompare) s.text_compare_selection.Select(path);
        else if (s.text_compare_selection.ready()) {
            if (!s.text_diff) s.text_diff = std::make_unique<ui::TextDiffWindow>();
            s.text_diff->SetAppearance(s.darkMode, ui::WindowEffectFromId(s.appPrefs.window_effect), s.accentColor);
            s.text_diff->Show(s.hwnd, s.text_compare_selection.source(), path,
                             s.darkMode, s.accentColor);
        }
        break;
    }
    case app::CmdViewRecentChanges:
        if (const auto* tab = ActiveTab(s)) {
            const auto path = app::RecentChangesMenuPath(*tab, false);
            if (!path.empty()) OpenChangeView(s, path);
        }
        break;
    case app::CmdOpenInNewTab: {
        app::Tab* tab = ActiveTab(s);
        if (!tab || !tab->snapshot) break;
        for (int index : tab->SelectedIndices()) {
            if (index < 0 || index >= static_cast<int>(tab->EntryCount())) continue;
            const fs::DirEntry& entry = tab->EntryAt(static_cast<size_t>(index));
            if (!entry.is_dir) continue;
            const std::wstring path = EntryFullPath(*tab, index);
            if (!path.empty()) NewTab(s, path);
        }
        break;
    }
    case app::CmdOpenPath:
    case app::CmdOpenShortcutLocation: {
        app::Tab* tab = ActiveTab(s);
        const std::wstring full = cmd == app::CmdOpenShortcutLocation
            ? SelectedShortcutTarget(tab) : tab ? SelectedFullPath(s) : L"";
        if (!full.empty()) {
            const std::wstring parent = fs::ParentPath(full);
            const size_t slash = full.find_last_of(L"\\/");
            const std::wstring leaf =
                slash == std::wstring::npos ? full : full.substr(slash + 1);
            if (!parent.empty() && !leaf.empty()) {
                NavigateTo(s, parent);
                SelectLaunchedFile(s, {parent, full, leaf});
            }
        }
        break;
    }
    case app::CmdCut: CollectToTray(s, true); break;
    case app::CmdCopy: CollectToTray(s, false); break;
    case app::CmdPaste: PasteIntoCurrent(s); break;
    case app::CmdDelete: DeleteSelected(s, false); break;
    case app::CmdDeletePermanently: DeleteSelected(s, true); break;
    case app::CmdRename: ShowRenameOverlay(s); break;
    case app::CmdBatchRename: ShowBatchRename(s); break;
    case app::CmdAdvancedSearch: ShowAdvancedSearch(s); break;
    case app::CmdRestoreRecycle: RestoreSelected(s); break;
    case app::CmdEmptyRecycle: EmptyRecycleBin(s); break;
    case app::CmdOpenRecycle: NavigateTo(s, app::MakeRecyclePath()); break;
    case app::CmdSelectAll: {
        app::Tab* tab = ActiveTab(s);
        if (!tab) break;
        std::vector<int> matches;
        app::CollectFilterMatches(*tab, &s.places, matches);
        tab->SelectIndices(matches);
        if (tab->selected_index >= 0) EnsureRowVisible(s, *tab, tab->selected_index);
        break;
    }
    case app::CmdInvertSelection: {
        app::Tab* tab = ActiveTab(s);
        if (!tab) break;
        std::vector<int> matches;
        app::CollectFilterMatches(*tab, &s.places, matches);
        tab->InvertIndices(matches);
        if (tab->selected_index >= 0) EnsureRowVisible(s, *tab, tab->selected_index);
        break;
    }
    case app::CmdSelectWildcard:
        if (FileGroupCollapseState(s) != app::FileGroupsMenuState::Collapsed) ShowWildcardSelect(s);
        break;
    case app::CmdProperties: {
        if (auto* tab = ActiveTab(s); tab && IsArchiveView(tab->current_path)) {
            s.ops.ShowProperties(tab->archive_file);
            return;
        }
        // Shell properties on the ops open thread. A multi-selection opens one
        // merged sheet (like Explorer) instead of the focused item's sheet.
        std::vector<std::wstring> paths;
        if (const app::Tab* tab = ActiveTab(s); IsRecycleTab(tab) && tab->snapshot) {
            for (int index : tab->SelectedIndices()) {
                if (index < 0 || index >= static_cast<int>(tab->EntryCount())) continue;
                const fs::DirEntry entry = tab->EntryAt(static_cast<size_t>(index));
                const std::wstring& full = entry.recycle_path.empty() ? entry.full_path : entry.recycle_path;
                if (!full.empty()) paths.push_back(ClipboardPath(full));
            }
        } else if (tab) {
            // Focused item first so single-sheet fallbacks show what the user right-clicked.
            const std::wstring focused = SelectedFullPath(s);
            if (!focused.empty()) paths.push_back(ClipboardPath(focused));
            for (const auto& full : SelectedFullPaths(*tab)) {
                if (full != focused) paths.push_back(ClipboardPath(full));
            }
        }
        if (!paths.empty()) s.ops.ShowProperties(paths);
        break;
    }
    case app::CmdOpenTerminal: {
        if (const auto* tab = ActiveTab(s); tab && !IsArchiveView(tab->current_path)) {
            const auto path = app::TerminalMenuPath(*tab, false);
            if (!path.empty()) s.ops.OpenTerminal(ClipboardPath(path));
        }
        break;
    }
    case app::CmdCopyPath: {
        // Item menu copies the selection; background menu copies the folder.
        app::Tab* tab = ActiveTab(s);
        if (tab && tab->SelectedCount() > 0) {
            CopySelectedPath(s);
            break;
        }
        std::wstring full = tab ? tab->current_path : L"";
        if (!full.empty()) ops::WriteClipboardText(ClipboardPath(full));
        break;
    }
    case app::CmdUndo:
        if (s.ops.CanUndo()) s.ops.Undo();
        break;
    case app::CmdNewFolder: CreateNewItem(s, true); break;
    case app::CmdNewFolderWithSelection: GroupSelectionIntoFolder(s); break;
    case app::CmdUngroupFolder: DissolveSelectedFolders(s); break;
    case app::CmdNewFile: CreateNewItem(s, false, true); break;
    case app::CmdNewTextFile: CreateNewItem(s, false); break;
    case app::CmdTags: {
        POINT point{};
        GetCursorPos(&point);
        ShowTagPicker(s, point);
        break;
    }
    case app::CmdColumnLayout:
        ToggleColumnLayout(s,-1);
        break;
    case app::CmdDetailsPanel:
        ToggleDetailsPanel(s);
        break;
    case app::CmdTerminalPanel:
        ToggleEmbeddedTerminal(s);
        break;
    case app::CmdLayoutSingle: ApplyLayoutPreset(s, app::LayoutPreset::Single); break;
    case app::CmdLayoutTwoVertical: ApplyLayoutPreset(s, app::LayoutPreset::TwoVertical); break;
    case app::CmdLayoutTwoHorizontal: ApplyLayoutPreset(s, app::LayoutPreset::TwoHorizontal); break;
    case app::CmdLayoutThree: ApplyLayoutPreset(s, app::LayoutPreset::Three); break;
    case app::CmdLayoutFourGrid: ApplyLayoutPreset(s, app::LayoutPreset::FourGrid); break;
    case app::CmdCopyToTarget: TransferToTarget(s, false); break;
    case app::CmdMoveToTarget: TransferToTarget(s, true); break;
    case app::CmdPinWorkspace: {
        ToggleWorkspacePin(s, PinCandidate(s));
        break;
    }
    case app::CmdPinNetwork: {
        std::wstring root = PinCandidate(s);
        if (root.empty()) {
            app::Tab* tab = ActiveTab(s);
            if (tab) root = tab->current_path;
        }
        if (IsUncPath(root)) {
            s.places.PinNetwork(root, L"");
            RequestUncProbe(s, root);
        }
        break;
    }
    case app::CmdSearchAll: {
        const auto q = app::ParseOmnibarQuery(s.paletteQuery, false);
        if (q.needle.empty()) break;
        NavigateTo(s, app::MakeSearchPath(q.needle));
        break;
    }
    case app::CmdInstallFullIndex:
        s.index.RequestInstallService();
        break;
    case app::CmdSettings:
        OpenSettingsTab(s, 0);
        break;
    case app::CmdSettingsContextMenu:
        OpenSettingsTab(s, 2);
        break;
    default:
            if (cmd >= app::CmdIndexBase) {
                const int idx = cmd - app::CmdIndexBase;
                if (idx >= 0 && idx < static_cast<int>(s.paletteHits.size())) {
                    const auto& hit = s.paletteHits[static_cast<size_t>(idx)];
                    if (hit.is_dir) NavigateTo(s, hit.path);
                    else {
                        s.ops.OpenWith(hit.path);
                        RecordRecentOpen(s, hit.path, app::PlaceItemKind::File);
                    }
                }
        } else if (cmd >= app::CmdRecentBase) {
            const int idx = cmd - app::CmdRecentBase;
            const auto recent = s.places.RecentFolderPaths();
            if (idx >= 0 && idx < static_cast<int>(recent.size()))
                NavigateTo(s, recent[static_cast<size_t>(idx)]);
        }
        break;
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ApplyWorkspacePinLabel(std::vector<ui::FluentMenuItem>& items, AppState& s,
                            const std::wstring& root) {
    const bool pinned = !root.empty() && !fs::IsVirtualPath(root) &&
        s.places.FindWorkspace(root) >= 0;
    for (auto& item : items) {
        if (item.command != app::CmdPinWorkspace) continue;
        item.text = pinned ? l10n::Get(l10n::StringId::UnpinWorkspace)
                           : l10n::Get(l10n::StringId::PinWorkspace);
        break;
    }
}

std::vector<ui::FluentMenuItem> BuildFinderItemMenu(
        AppState& s, bool can_undo, const std::wstring& undo_label) {
    if (IsRecycleTab(ActiveTab(s)))
        return app::BuildRecycleItemMenu(can_undo, undo_label);
    if (const auto* phone = ActiveTab(s); phone && app::HasDeviceSelection(*phone)) {
        const bool folder = phone->SelectedCount() == 1 && phone->EntryAt(
            static_cast<size_t>(phone->SelectedIndices().front())).is_dir;
        return app::BuildDeviceItemMenu(BuildCommandContext(s), folder);
    }
    const app::Tab* tab = ActiveTab(s);
    bool folder = false;
    if (tab && tab->snapshot) {
        for (int index : tab->SelectedIndices()) {
            if (index >= 0 && index < static_cast<int>(tab->EntryCount()) &&
                tab->EntryAt(static_cast<size_t>(index)).is_dir) {
                folder = true;
                break;
            }
        }
    }
    std::vector<ui::FluentMenuItem> items = app::BuildItemMenu(can_undo, undo_label, folder);
    if (tab) {
        app::AppendTextCompareCommands(items, s.appPrefs.text_compare_enabled,
            app::TextCompareMenuPath(*tab), s.text_compare_selection.ready());
        app::AppendRecentChangesCommand(items, app::RecentChangesMenuPath(*tab, false),
            s.appPrefs.change_tracking_enabled);
    }
    const auto pin_path = tab && folder && tab->SelectedCount() == 1 ? PinCandidate(s) : std::wstring{};
    ApplyWorkspacePinLabel(items, s, pin_path);
    AppendQuickAccessCommand(s, items, QuickAccessTargets(tab, false));
    const auto paths = tab ? SelectedFullPaths(*tab) : std::vector<std::wstring>{};
    const int quick_count = std::min(7, static_cast<int>(s.places.tags.size()));
    ui::FluentMenuItem quick_tags;
    quick_tags.command = app::CmdTags;
    quick_tags.quick_swatches.reserve(static_cast<size_t>(quick_count));
    for (int i = 0; i < quick_count; ++i) {
        const auto& tag = s.places.tags[static_cast<size_t>(i)];
        ui::FluentMenuSwatch swatch;
        swatch.command = app::CmdTagBase + i;
        swatch.tooltip = tag.name;
        swatch.color = ui::HexColor(tag.rgb);
        const auto state = s.places.GetSelectionState(tag.id, paths);
        swatch.checked = state == app::TagSelectionState::All;
        swatch.mixed = state == app::TagSelectionState::Mixed;
        quick_tags.quick_swatches.push_back(std::move(swatch));
    }
    const auto picker = std::find_if(items.begin(), items.end(), [](const ui::FluentMenuItem& item) {
        return item.command == app::CmdTags;
    });
    if (!quick_tags.quick_swatches.empty()) items.insert(picker, std::move(quick_tags));
    // Search results mix folders, so keep "reveal in containing folder"
    // with the other open/navigation commands in item menus.
    if (!SelectedShortcutTarget(tab).empty()) {
        ui::FluentMenuItem location;
        location.command = app::CmdOpenShortcutLocation;
        location.text = l10n::Get(l10n::StringId::OpenLocation);
        location.glyph = L"\xE8B7";
        items.insert(items.begin() + 1, std::move(location));
    }
    std::wstring view_kind;
    if (tab && app::ParsePulsePath(tab->current_path, &view_kind, nullptr) &&
        view_kind == L"search") {
        ui::FluentMenuItem open_path;
        open_path.command = app::CmdOpenPath;
        open_path.text = l10n::Get(l10n::StringId::OpenPath);
        open_path.glyph = L"\xE8B7"; // folder glyph, same family as kGlyphFolder
        items.insert(items.begin() + 1, std::move(open_path));
    }
    const auto context = BuildCommandContext(s);
    std::erase_if(items, [&](const auto& item) {
        if (item.command == app::CmdPinNetwork) return !IsUncPath(pin_path);
        if (item.command == app::CmdPinWorkspace) return pin_path.empty() || !context.can_pin_workspace;
        if (item.command == app::CmdOpenTerminal) return !context.terminal_available;
        return false;
    });
    if (app::IsCommandEnabled(app::CmdBatchRename, context)) {
        items.push_back(app::BuildCommandMenuItem(app::CmdBatchRename, context));
        items.back().text += L"…";
    }
    if (app::IsCommandEnabled(app::CmdDisplayAlias, context))
        items.push_back(app::BuildCommandMenuItem(app::CmdDisplayAlias, context));
    if (app::IsCommandEnabled(app::CmdNewFolderWithSelection, context)) {
        items.push_back(app::BuildCommandMenuItem(app::CmdNewFolderWithSelection, context));
        items.back().text += L"…";
    }
    if (app::IsCommandEnabled(app::CmdUngroupFolder, context))
        items.push_back(app::BuildCommandMenuItem(app::CmdUngroupFolder, context));
    if (app::IsCommandEnabled(app::CmdCopyToTarget, context) || app::IsCommandEnabled(app::CmdMoveToTarget, context)) {
        items.push_back(app::BuildCommandMenuItem(app::CmdCopyToTarget, context));
        items.push_back(app::BuildCommandMenuItem(app::CmdMoveToTarget, context));
    }
    if (std::any_of(paths.begin(), paths.end(), pulse::path::IsDriveRootPath))
        app::RestrictDriveItemMenu(items, paths.size() == 1);
    app::AppendEjectDriveCommand(items, paths.size() == 1 && fs::IsOpticalDriveRoot(paths.front()));
    if (tab) AppendCloudCommands(s, *tab, items);
    if (tab) AppendArchiveFileCommands(items, *tab, paths);
    app::OrganizeItemMenu(items);
    return items;
}

// Lowercased common extension of the selection; "" for folders / mixed types.
std::wstring CommonExtension(const app::Tab& tab,
                                    const std::vector<int>& indices) {
    if (!tab.snapshot) return L"";
    std::wstring ext;
    for (int index : indices) {
        if (index < 0 || index >= static_cast<int>(tab.EntryCount())) return L"";
        const fs::DirEntry& e = tab.EntryAt(static_cast<size_t>(index));
        if (e.is_dir) return L"";
        const auto pos = e.name.find_last_of(L'.');
        if (pos == std::wstring::npos || pos == 0 || pos + 1 >= e.name.size()) return L"";
        std::wstring one = e.name.substr(pos);
        for (auto& c : one) c = static_cast<wchar_t>(std::towlower(c));
        if (ext.empty()) ext = std::move(one);
        else if (ext != one) return L"";
    }
    return ext;
}

std::wstring StaticVerbKey(const app::Tab& tab, const std::vector<int>& indices) {
    const std::wstring ext = CommonExtension(tab, indices);
    if (!ext.empty()) return ext;
    if (!tab.snapshot || indices.empty()) return L"";
    bool all_dirs = true;
    bool all_drives = true;
    for (int index : indices) {
        if (index < 0 || index >= static_cast<int>(tab.EntryCount())) return L"";
        const fs::DirEntry& e = tab.EntryAt(static_cast<size_t>(index));
        if (!e.is_dir) {
            all_dirs = false;
            all_drives = false;
            break;
        }
        if (!pulse::path::IsDriveRootPath(EntryFullPath(tab, index))) all_drives = false;
    }
    if (!all_dirs) return L"";
    return all_drives ? std::wstring(ipc::kDriveVerbKey) : std::wstring(ipc::kFolderVerbKey);
}

// Registry static verbs are read off the UI thread and cached per extension;
// the reader posts WM_SHELL_VERBS back when done.
void PrefetchStaticVerbs(AppState& s, const std::wstring& ext) {
    if (!s.context_menu.RequestStaticPrefetch(ext)) return;
    const auto mailbox = s.shell_verbs_mailbox;
    if (!mailbox) return;
    std::thread([mailbox, ext] {
        mailbox->Publish(ShellVerbsResult{ ext, app::EnumerateStaticVerbs(ext) });
    }).detach();
}

DWORD WINAPI ShellRegistryWatch(LPVOID param) {
    const std::unique_ptr<app::ShellRegistryWatchContext> context(
        static_cast<app::ShellRegistryWatchContext*>(param));
    const HANDLE stop = context->stop;
    struct Watch {
        HKEY key = nullptr;
        HANDLE event = nullptr;
    };
    Watch watches[3]{};
    auto open = [](HKEY root, const wchar_t* sub, Watch& w) {
        if (RegOpenKeyExW(root, sub, 0, KEY_NOTIFY, &w.key) != ERROR_SUCCESS) return;
        w.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (w.event)
            RegNotifyChangeKeyValue(w.key, TRUE, REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET,
                                    w.event, TRUE);
    };
    open(HKEY_CURRENT_USER, L"Software\\Classes", watches[0]);
    open(HKEY_LOCAL_MACHINE, L"Software\\Classes", watches[1]);
    open(HKEY_CURRENT_USER,
         L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts", watches[2]);
    HANDLE wait[4]{ stop, nullptr, nullptr, nullptr };
    DWORD count = 1;
    for (int i = 0; i < 3; ++i)
        if (watches[i].event) wait[count++] = watches[i].event;
    for (;;) {
        const DWORD result = WaitForMultipleObjects(count, wait, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0 || result == WAIT_FAILED) break;
        if (!context->notifications || !context->notifications->Publish(true)) break;
        for (int i = 0; i < 3; ++i) {
            if (watches[i].key && watches[i].event)
                RegNotifyChangeKeyValue(watches[i].key, TRUE,
                                        REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET,
                                        watches[i].event, TRUE);
        }
    }
    for (auto& w : watches) {
        if (w.event) CloseHandle(w.event);
        if (w.key) RegCloseKey(w.key);
    }
    return 0;
}

void StartShellRegistryWatch(AppState& s) {
    if (g_shell_watch_thread) return;
    g_shell_watch_stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!g_shell_watch_stop) return;
    auto context = std::make_unique<app::ShellRegistryWatchContext>();
    context->notifications = s.shell_registry_mailbox;
    // The worker retains its own handle if shutdown's bounded wait times out.
    if (context->DuplicateStop(g_shell_watch_stop)) {
        g_shell_watch_thread = CreateThread(nullptr, 0, ShellRegistryWatch, context.get(), 0, nullptr);
    }
    if (g_shell_watch_thread) context.release();
    else {
        CloseHandle(g_shell_watch_stop);
        g_shell_watch_stop = nullptr;
    }
}

void StopShellRegistryWatch() {
    app::StopShellRegistryWatchHandles(g_shell_watch_stop, g_shell_watch_thread);
}

void SeedShellVerbCache(AppState& s) {
    std::unordered_map<std::wstring, std::vector<app::StaticVerb>> machine;
    if (!app::LoadMachineStaticVerbCache(machine) || machine.empty()) return;
    std::vector<std::wstring> extensions;
    extensions.reserve(machine.size());
    for (const auto& [ext, verbs] : machine) extensions.push_back(ext);
    s.context_menu.MergeStaticCache(std::move(machine));
    const auto mailbox = s.shell_verbs_mailbox;
    if (!mailbox) return;
    std::thread([mailbox, extensions = std::move(extensions)] {
        size_t n = 0;
        for (const auto& ext : extensions) {
            if (n++ > 400) break;
            if (!mailbox->Publish(ShellVerbsResult{ ext, app::EnumerateStaticVerbs(ext) }))
                break;
        }
    }).detach();
}

// Fired on WM_RBUTTONDOWN (prefetch) and again on menu open (no-op when the
// target is unchanged): pulse_shell starts building the COM menu while the
// Fluent menu fades in.
void StartCtxQuery(AppState& s, std::vector<std::wstring> paths,
                          bool background, const std::wstring& ext) {
    std::wstring query_key = ext;
    bool device_context = false;
    if (const auto* tab = ActiveTab(s)) {
        if (background && app::IsDeviceTab(tab)) {
            paths = {app::DeviceRegistry::Instance().FolderShellId(tab->current_path)};
            device_context = true;
        } else if (app::HasDeviceSelection(*tab)) {
            paths = app::DeviceSelectedIds(*tab);
            device_context = true;
        }
    }
    if (device_context) {
        std::erase(paths, std::wstring{});
        if (paths.empty()) { s.context_menu.Close(); return; }
        query_key = L":device:" + paths.front();
    }
    s.context_menu.StartQuery(s.ctxMenuPrefs, s.hwnd, std::move(paths),
        background, query_key, (GetKeyState(VK_SHIFT) & 0x8000) != 0,
        ClipboardPath, [&s](const std::wstring& extension) {
            if (!extension.starts_with(L":device:")) PrefetchStaticVerbs(s, extension);
        }, ActiveTab(s) ? ActiveTab(s)->view_generation : 0);
    PumpShellMenuMessages(s);
}

void MaybePrefetchCtxMenu(AppState& s) {
    if (s.context_menu.menu_open() || s.safeMode || GetForegroundWindow() != s.hwnd) return;
    if (s.hoverRow < 0) {
        const auto* tab = ActiveTab(s);
        if (!tab || tab->current_path.empty() || (fs::IsVirtualPath(tab->current_path) && !app::IsDeviceTab(tab)) ||
            IsArchiveView(tab->current_path)) {
            s.context_menu.Close();
            return;
        }
        StartCtxQuery(s, {tab->current_path}, true, ipc::kBackgroundVerbKey);
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (s.ctxHoverSince == 0 || now - s.ctxHoverSince < 150) return;
    app::Pane* pane = s.hoverPaneIndex >= 0 ? PaneAtSlot(s, s.hoverPaneIndex) : s.pane;
    app::Tab* tab = pane ? pane->ActiveTab() : nullptr;
    if (!tab || !tab->snapshot || (fs::IsVirtualPath(tab->current_path) && !app::IsDeviceTab(tab))) return;
    if (s.hoverRow >= tab->CountBound()) return;
    std::wstring path = EntryFullPath(*tab, s.hoverRow);
    if (path.empty()) return;
    std::vector<std::wstring> paths;
    std::wstring ext;
    if (tab->IsSelected(s.hoverRow)) {
        paths = SelectedFullPaths(*tab);
        ext = StaticVerbKey(*tab, tab->SelectedIndices());
    } else {
        paths.push_back(path);
        ext = StaticVerbKey(*tab, { s.hoverRow });
    }
    if (!paths.empty()) StartCtxQuery(s, std::move(paths), false, ext);
}

// Drain Explorer-menu replies already sitting in the queue. COM handlers are
// slow on a cold load; the fast+complete path is: prefetch on mouse-down,
// reuse the last layout for this extension so mouse-up paints a full menu,
// then swap in this session's live ids when RSP_CTX_ITEMS lands.
void PumpShellMenuMessages(AppState& s) {
    MSG msg{};
    while (PeekMessageW(&msg, s.hwnd, WM_SHELLCTX_ITEMS, WM_SHELLCTX_ITEMS, PM_REMOVE) ||
           PeekMessageW(&msg, s.hwnd, WM_SHELL_VERBS, WM_SHELL_VERBS, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

void WaitForShellMenuReady(AppState& s) {
    s.context_menu.WaitUntilReady(s.hwnd, [&s] { PumpShellMenuMessages(s); });
}

void ScheduleFolderRefresh(AppState& s) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || (fs::IsVirtualPath(tab->current_path) && !app::IsDeviceTab(tab))) return;
    s.store.MarkDirty(tab->current_path);
    RefreshActiveTab(s);
    // Bandizip / 7-Zip often return from InvokeCommand before the archive
    // lands on disk; a second pass catches the late create. Unarmed UNC
    // panes poll once a second from the UI timer.
    s.context_menu.ScheduleFolderRefresh(GetTickCount64());
}

// Static verbs first (they were in the first frame), then COM items. A COM
// has_children header plus its following child rows become one nested entry
// (one-level flyout in the menu).
std::vector<ui::FluentMenuItem> ExplorerMenu(
    AppState& s, const std::vector<ui::FluentMenuItem>& base) {
    bool changed = false;
    auto display = s.context_menu.BuildDisplay(s.ctxMenuPrefs, base, changed);
    if (changed) s.ctxMenuPrefs.Save();
    return display;
}

void RefreshOpenCtxMenu(AppState& s) {
    if (!s.context_menu.menu_open() || !s.menu || !s.menu->IsOpen()) return;
    const bool can_undo = s.ops.CanUndo();
    const auto label = can_undo ? s.ops.UndoLabel() : l10n::Get(l10n::StringId::Undo);
    s.context_menu.UpdateCommandState(app::CmdUndo, label, can_undo);
    s.menu->UpdateCommandState(app::CmdUndo, label, can_undo);
    if (s.menu->ReplaceItems(ExplorerMenu(s, s.context_menu.base_items())))
        s.context_menu.NotePatchedDisplay();
}

// Dispatch for the merged Explorer rows. Returns true when cmd was a shell
// row (or the menu was dismissed) and no built-in dispatch should run.
bool HandleShellMenuCommand(AppState& s, int cmd) {
    return s.context_menu.ExecuteShellCommand(cmd,
        [&s] { WaitForShellMenuReady(s); }, [&s] { ScheduleFolderRefresh(s); });
}

void ShowItemContextMenu(AppState& s, POINT screen_pt) {
    if (BuildCommandContext(s).shell_selection && EnsureMenu(s)) {
        std::vector<ui::FluentMenuItem> items;
        ui::FluentMenuItem open; open.command = app::CmdOpen; open.text = l10n::Get(l10n::StringId::Open);
        items.push_back(std::move(open));
        items.push_back(app::BuildCommandMenuItem(app::CmdProperties, BuildCommandContext(s)));
        s.menu->SetTheme(s.darkMode, s.accentColor);
        const int command = s.menu->TrackPopup(screen_pt, std::move(items));
        if (command == app::CmdOpen) OpenSelected(s);
        else if (command) DispatchMenuCommand(s, command);
        return;
    }
    if(DeferContentSelection(s,[=](AppState& v){ShowItemContextMenu(v,screen_pt);})) return;
    if (!EnsureMenu(s)) return;
    app::Tab* tab = ActiveTab(s);
    if (tab && IsArchiveView(tab->current_path)) {
        s.context_menu.Close();
        const int command = s.menu->TrackPopup(screen_pt, ArchiveViewMenu(*tab, false));
        if (command != app::CmdNone) DispatchMenuCommand(s, command);
        return;
    }
    std::vector<std::wstring> paths;
    std::vector<app::CopyPathTarget> copy_targets;
    if (tab) {
        const auto indices = tab->SelectedIndices();
        paths.reserve(indices.size());
        copy_targets.reserve(indices.size());
        for (const int index : indices) {
            auto path = EntryFullPath(*tab, index);
            if (path.empty()) continue;
            paths.push_back(path);
            copy_targets.push_back({std::move(path), tab->EntryAt(static_cast<size_t>(index)).is_dir});
        }
    }
    if (tab && !paths.empty() && !IsRecycleTab(tab))
        StartCtxQuery(s, paths, false, StaticVerbKey(*tab, tab->SelectedIndices()));
    s.context_menu.SeedComItemsFromCache();

    std::wstring undoLabel = s.ops.UndoLabel();
    const auto quick_paths = QuickAccessTargets(tab, false);
    auto base_items = BuildFinderItemMenu(s, s.ops.CanUndo(), undoLabel);
    app::ConfigureCopyPathMenu(base_items, copy_targets);
    s.context_menu.OpenMenu(base_items);
    auto display = IsRecycleTab(tab) ? app::ApplyBuiltinMenuPrefs(std::move(base_items),
                                         s.ctxMenuPrefs, app::BuiltinMenuSurface::Item)
                                     : ExplorerMenu(s, s.context_menu.base_items());
    const int quick_count = std::min(7, static_cast<int>(s.places.tags.size()));

    const int cmd = s.menu->TrackPopup(screen_pt, std::move(display));
    s.context_menu.CloseMenu();
    if (HandleShellMenuCommand(s, cmd)) return;
    if (HandleCopyPathMenuCommand(cmd, copy_targets, s.hwnd)) return;
    if (cmd == app::CmdEjectDrive && paths.size() == 1) {
        s.ops.ExecuteVerb(paths.front(), L"eject");
        return;
    }
    if (HandleQuickAccessCommand(s, cmd, quick_paths)) return;
    if (cmd == app::CmdTags) ShowTagPicker(s, screen_pt);
    else if (cmd >= app::CmdTagBase && cmd < app::CmdTagBase + quick_count)
        ToggleTagForSelection(s, s.places.tags[static_cast<size_t>(cmd - app::CmdTagBase)].id, paths);
    else if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
}

void ShowBackgroundContextMenu(AppState& s, POINT screen_pt) {
    if (!EnsureMenu(s)) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (IsArchiveView(tab->current_path)) {
        s.context_menu.Close();
        const int command = s.menu->TrackPopup(screen_pt, ArchiveViewMenu(*tab, true));
        if (command != app::CmdNone) DispatchMenuCommand(s, command);
        return;
    }
    if (app::IsDeviceTab(tab)) {
        StartCtxQuery(s, {tab->current_path}, true, L":device:background");
        s.context_menu.OpenMenu(app::BuildDeviceBackgroundMenu(BuildCommandContext(s)));
        const int cmd = s.menu->TrackPopup(screen_pt, ExplorerMenu(s, s.context_menu.base_items()));
        s.context_menu.CloseMenu();
        if (HandleShellMenuCommand(s, cmd)) return;
        if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
        return;
    }
    std::wstring kind;
    app::ParsePulsePath(tab->current_path, &kind, nullptr);
    app::BackgroundViewOptions view_options;
    view_options.view_mode = tab->EffectiveViewMode();
    if (fs::SupportsFlatListing(tab->current_path)) view_options.flat_view = tab->FlatView();
    view_options.sort_column = tab->sort_column;
    view_options.sort_direction = tab->sort_direction;
    view_options.secondary_sort = tab->secondary_sort;
    view_options.folder_sort = s.appPrefs.folder_sort_mode;
    view_options.group_mode = tab->group_mode;
    view_options.group_direction = tab->group_direction;
    if (tab->EffectiveViewMode() == ui::ViewMode::Details)
        view_options.file_groups = FileGroupCollapseState(s);
    view_options.can_sort = kind != L"starred" && kind != L"recent";
    view_options.indexed_search = (kind == L"search" || kind == L"saved-search") && !tab->content_results;
    view_options.show_path = tab->FlatView() || kind == L"search" || kind == L"saved-search" || kind == L"recycle";
    view_options.filesystem = !tab->current_path.empty() && !fs::IsVirtualPath(tab->current_path);
    const auto workspace_path = view_options.filesystem ? tab->current_path : std::wstring{};
    const ops::NameInput menu_origin{tab->network_identity, tab->navigation_revision, workspace_path};
    if (kind == L"home") {
        s.context_menu.Close();
        auto items = app::ApplyBuiltinMenuPrefs(app::BuildHomeBackgroundMenu(),
            s.ctxMenuPrefs, app::BuiltinMenuSurface::Background);
        const int cmd = s.menu->TrackPopup(screen_pt, std::move(items));
        if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
        return;
    }
    if (IsRecycleTab(tab)) {
        const bool can_empty = tab->snapshot && tab->EntryCount() != 0;
        const std::wstring undoLabel = s.ops.UndoLabel();
        auto items = app::BuildRecycleBackgroundMenu(s.ops.CanUndo(), undoLabel, can_empty);
        app::AppendBackgroundViewCommands(items, view_options);
        items = app::ApplyBuiltinMenuPrefs(std::move(items), s.ctxMenuPrefs, app::BuiltinMenuSurface::Background);
        s.context_menu.OpenMenu(std::move(items));
        const int cmd = s.menu->TrackPopup(screen_pt, s.context_menu.base_items());
        s.context_menu.CloseMenu();
        if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
        return;
    }
    if (tab && !tab->current_path.empty() && !fs::IsVirtualPath(tab->current_path))
        StartCtxQuery(s, { tab->current_path }, true, ipc::kBackgroundVerbKey);
    s.context_menu.SeedComItemsFromCache();

    std::wstring undoLabel = s.ops.UndoLabel();
    bool canPaste = CanPasteIntoCurrent(s);
    const uint32_t clipboard_sequence = GetClipboardSequenceNumber();
    const bool can_create = !tab->net_readonly && app::IsShortcutFileSystemPath(workspace_path);
    const auto content = can_create ? ops::QueryClipboardContent() : ops::ClipboardContent{};
    const bool can_paste_shortcut = can_create &&
        s.clipboard_availability.CopiedPathsAvailable(clipboard_sequence);
    const auto recent_changes_path = app::RecentChangesMenuPath(*tab, true);
    const auto terminal_path = app::TerminalMenuPath(*tab, true);
    auto base_items = app::BuildBackgroundMenu(canPaste, s.ops.CanUndo(), undoLabel, can_paste_shortcut,
        content.kind != ops::ClipboardContentKind::None);
    const app::CopyPathTarget copy_targets[] = {{tab->current_path, true}};
    app::ConfigureCopyPathMenu(base_items, copy_targets);
    if (terminal_path.empty())
        std::erase_if(base_items, [](const auto& item) { return item.command == app::CmdOpenTerminal; });
    app::AppendRecentChangesCommand(base_items, recent_changes_path, s.appPrefs.change_tracking_enabled);
    app::AppendBackgroundViewCommands(base_items, view_options);
    ApplyWorkspacePinLabel(base_items, s, workspace_path);
    const auto quick_paths = QuickAccessTargets(tab, true);
    AppendQuickAccessCommand(s, base_items, quick_paths);
    using B = app::BuiltinMenuItem;
    uint32_t unavailable = 0;
    if (!can_create) unavailable |= app::BuiltinMenuBit(B::NewMenu);
    if (!IsUncPath(workspace_path)) unavailable |= app::BuiltinMenuBit(B::PinNetwork);
    if (workspace_path.empty()) {
        unavailable |= app::BuiltinMenuBit(B::PinWorkspace) | app::BuiltinMenuBit(B::CopyPath) |
            app::BuiltinMenuBit(B::Paste);
    }
    if (!tab->EntryCount()) unavailable |= app::BuiltinMenuBit(B::SelectCommands);
    base_items = app::FilterBuiltinMenuItems(std::move(base_items), unavailable);
    if (workspace_path.empty()) {
        s.context_menu.Close();
        auto items = app::ApplyBuiltinMenuPrefs(std::move(base_items), s.ctxMenuPrefs, app::BuiltinMenuSurface::Background);
        const int command = s.menu->TrackPopup(screen_pt, std::move(items));
        if (command != app::CmdNone) DispatchMenuCommand(s, command);
        return;
    }
    s.context_menu.OpenMenu(std::move(base_items));
    auto display = ExplorerMenu(s, s.context_menu.base_items());

    const int cmd = s.menu->TrackPopup(screen_pt, std::move(display));
    s.context_menu.CloseMenu();
    if (HandleShellMenuCommand(s, cmd)) return;
    if (HandleCopyPathMenuCommand(cmd, copy_targets, s.hwnd)) return;
    if (HandleQuickAccessCommand(s, cmd, quick_paths)) return;
    if (cmd == app::CmdPasteAsFile) {
        if (!workspace_path.empty() && content.kind != ops::ClipboardContentKind::None)
            PromptCreateItem(s, menu_origin, content);
        return;
    }
    if (!CanDispatchNewItem(s, cmd, menu_origin)) return;
    if (cmd == app::CmdPasteShortcut) {
        QueuePasteShortcuts(s, workspace_path, clipboard_sequence);
        return;
    }
    if (cmd == app::CmdViewRecentChanges) { OpenChangeView(s, recent_changes_path); return; }
    if (cmd == app::CmdPinWorkspace) { ToggleWorkspacePin(s, workspace_path); return; }
    if (cmd == app::CmdPinNetwork && IsUncPath(workspace_path)) {
        s.places.PinNetwork(workspace_path, L"");
        RequestUncProbe(s, workspace_path);
        return;
    }
    if (cmd == app::CmdOpenTerminal) {
        if (!terminal_path.empty()) s.ops.OpenTerminal(ClipboardPath(terminal_path));
        return;
    }
    if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
}

void ShowNewDropdown(AppState& s, D2D1_RECT_F anchor) {
    const auto* tab = ActiveTab(s);
    if (!tab || IsArchiveView(tab->current_path)) return;
    if (!EnsureMenu(s)) return;
    if (anchor.right <= anchor.left) anchor = s.renderer.NewCommandRect(static_cast<float>(s.compositor.Width()));
    if (anchor.right <= anchor.left) {
        const float width = static_cast<float>(s.compositor.Width());
        const auto layout = ui::MakeToolbarLayout(width, s.scale, s.renderer.ToolbarTop(), s.renderer.Margin(),
            s.renderer.NewButtonWidthPx(true), s.renderer.EffectiveSidebarWidth(width), 0, false, 0.0f, s.appPrefs.toolbar_order);
        anchor = layout.overflow;
    }
    POINT pt{static_cast<LONG>(anchor.left), static_cast<LONG>(anchor.bottom)};
    ClientToScreen(s.hwnd, &pt);
    if (app::IsDeviceTab(tab)) {
        if (app::DeviceRegistry::Instance().FolderWritable(tab->current_path)) CreateNewItem(s, true);
        return;
    }
    if (tab->current_path.empty() || fs::IsVirtualPath(tab->current_path)) return;
    const ops::NameInput menu_origin{tab->network_identity, tab->navigation_revision, tab->current_path};
    SetMenuToggleRect(s, anchor);
    if (s.safeMode) {
        const int cmd = s.menu->TrackToolbarPopup(pt, app::BuildNewMenu());
        if (cmd != app::CmdNone && CanDispatchNewItem(s, cmd, menu_origin)) DispatchMenuCommand(s, cmd);
        return;
    }
    StartCtxQuery(s, { tab->current_path }, true, ipc::kBackgroundVerbKey);
    s.context_menu.SeedComItemsFromCache();
    ui::FluentMenuItem create;
    create.command = app::CmdNewMenu;
    create.text = l10n::Get(l10n::StringId::New);
    create.children = app::BuildNewMenu();
    create.live_update = true;
    s.context_menu.OpenMenu({ std::move(create) }, true);
    const int cmd = s.menu->TrackToolbarPopup(pt, ExplorerMenu(s, s.context_menu.base_items()));
    s.context_menu.CloseMenu();
    if (HandleShellMenuCommand(s, cmd)) return;
    if (cmd != app::CmdNone && CanDispatchNewItem(s, cmd, menu_origin)) DispatchMenuCommand(s, cmd);
}

// ---------------------------------------------------------------------------
// Stage 1B-2: OLE drag & drop wiring.
void ShowSplitDropdown(AppState& s, int pane_index) {
    if (!EnsureMenu(s)) return;
    const float width = static_cast<float>(s.compositor.Width());
    const float left = s.renderer.EffectiveSidebarWidth(width);
    const auto layout = ui::MakeToolbarLayout(width, s.scale, s.renderer.ToolbarTop(), s.renderer.Margin(),
        s.renderer.NewButtonWidthPx(width-left < 600*s.scale), left,
        s.pane ? s.pane->filter_expand : 0.0f, false, 0.0f, s.appPrefs.toolbar_order);
    auto anchor = layout.commands[6].right > layout.commands[6].left ? layout.commands[6] : layout.overflow;
    if (pane_index >= 0) {
        const auto vm = BuildVm(s);
        if (pane_index >= static_cast<int>(vm.pane_slots.size())) return;
        anchor = s.renderer.PaneSplitButtonRect(vm.pane_slots[static_cast<size_t>(pane_index)].rect);
        if (anchor.right <= anchor.left) return;
    }
    POINT pt{static_cast<LONG>(anchor.left), static_cast<LONG>(anchor.bottom)};
    ClientToScreen(s.hwnd, &pt);
    SetMenuToggleRect(s, anchor);
    const auto items = app::BuildSplitMenu(static_cast<int>(LayoutOf(s)), BuildCommandContext(s));
    int cmd = s.menu->TrackToolbarPopup(pt, items);
    if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
}

// ---------------------------------------------------------------------------
// Browser-style tab groups: named + colored; strip chips open the group popup.
// ---------------------------------------------------------------------------
void RefreshSidebarModel(AppState& s) {
    auto system_networks = std::move(s.sidebar.system_networks);
    s.sidebar = app::BuildSidebarModel(&s.recycle_info);
    s.sidebar.system_networks = std::move(system_networks);
    if (const auto roots = app::CloudRootCatalog()) {
        s.sidebar.cloud.clear();
        for (const auto& root : *roots) {
            app::SidebarEntry entry;
            entry.path = root.path;
            entry.label = root.label;
            entry.glyph = L"\xE753";
            entry.fallback = L"Cloud";
            entry.color = ui::HexColor(app::CloudRootColor(root));
            s.sidebar.cloud.push_back(std::move(entry));
        }
    }
    s.home_catalog.Refresh(s.appPrefs.home_quick_access);
    s.home_catalog.FillDriveLabels(s.sidebar);
    for (const auto& device : app::DeviceRegistry::Instance().Devices()) {
        app::SidebarEntry entry;
        entry.label = device.name;
        entry.path = fs::DeviceOpenTarget(device);
        entry.glyph = L"\xE8EA";
        entry.fallback = L"MTP";
        entry.color = ui::HexColor(0x38BDF8);
        if (device.locked) {
            entry.badge = l10n::Get(l10n::StringId::DeviceLocked);
            entry.badge_rgb = 0xD97706;
            entry.detail = l10n::Get(l10n::StringId::DeviceLockedMessage);
        }
        s.sidebar.drives.push_back(std::move(entry));
    }
    SyncSavedSearchSidebar(s);
}

app::SidebarEntry* QuickAccessEntryForPath(AppState& s,
                                                   const std::wstring& path) {
    for (auto* group : { &s.sidebar.quick_access, &s.sidebar.cloud, &s.sidebar.starred }) {
        for (auto& entry : *group) {
            if (entry.path.empty() || entry.path == app::MakeRecyclePath()) continue;
            if (_wcsicmp(entry.path.c_str(), path.c_str()) == 0)
                return &entry;
        }
    }
    return nullptr;
}

void ShowStarredBadgeEditor(AppState& s, const std::wstring& path,
                                    POINT screen_pt) {
    const std::wstring target_path = path;
    const app::StarredItem* initial = s.places.FindStarred(target_path);
    app::SidebarEntry* quick_access = QuickAccessEntryForPath(s, target_path);
    if ((!initial && !quick_access) || !EnsureMenu(s)) return;
    const bool starred = initial != nullptr;
    constexpr int kCustomColor = 30100;
    const auto* saved_badge = s.places.FindQuickAccessBadge(target_path);
    uint32_t color = initial ? initial->badge_rgb : saved_badge ? saved_badge->badge_rgb : quick_access->badge_rgb;
    std::wstring current_text = initial ? initial->badge : saved_badge ? saved_badge->badge : quick_access->badge;
    s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::BadgeTextHint));
    s.menu->SetInitialFilterText(current_text);
    s.menu->SetFilterMinWidth(260.0f);
    auto apply_badge = [&](const std::wstring& text) {
        if (starred) {
            if (!s.places.FindStarred(target_path)) return false;
            s.places.SetStarredBadge(target_path, text, color);
        } else {
            auto* current = QuickAccessEntryForPath(s, target_path);
            if (!current) return false;
            current->badge = text.substr(0, 12);
            current->badge_rgb = color;
            s.places.SetQuickAccessBadge(target_path, text, color);
        }
        return true;
    };
    auto build = [&](const std::wstring& query) {
        current_text = query.substr(0, 12);
        if (!apply_badge(query)) {
            s.menu->Dismiss();
            return std::vector<ui::FluentMenuItem>{};
        }
        InvalidateRect(s.hwnd, nullptr, FALSE);
        std::vector<ui::FluentMenuItem> items;
        ui::FluentMenuItem strip;
        const auto& palette = TagColorPalette(s);
        for (int i = 0; i < static_cast<int>(palette.size()); ++i) {
            ui::FluentMenuSwatch sw;
            sw.command = app::CmdTabColorBase + i;
            sw.color = ui::HexColor(palette[static_cast<size_t>(i)]);
            sw.checked = color == palette[static_cast<size_t>(i)];
            strip.quick_swatches.push_back(sw);
        }
        items.push_back(std::move(strip));
        ui::FluentMenuItem custom;
        custom.command = kCustomColor;
        custom.text = l10n::Get(l10n::StringId::CustomColor);
        custom.has_swatch = true;
        custom.swatch_color = ui::HexColor(color);
        custom.separator_after = true;
        items.push_back(std::move(custom));
        return items;
    };
    auto apply_color = [&](uint32_t next) {
        color = next;
        return apply_badge(current_text);
    };
    for (;;) {
        auto items = build(current_text);
        if (items.empty()) break;
        const int cmd = s.menu->TrackPopup(screen_pt,
            std::move(items),
            [&](const std::wstring& query) { return build(query); });
        const auto& palette = TagColorPalette(s);
        if (cmd >= app::CmdTabColorBase &&
            cmd < app::CmdTabColorBase + static_cast<int>(palette.size())) {
            apply_color(palette[static_cast<size_t>(cmd - app::CmdTabColorBase)]);
            break;
        }
        if (cmd == kCustomColor) {
            uint32_t picked = color;
            if (ui::ColorPickerPopup::Pick(s.hwnd, &s.compositor, s.menu.get(),
                                           s.scale, screen_pt, picked, s.darkMode, picked)) {
                if (!apply_color(picked)) break;
                AppendCustomTagColor(s, picked);
                continue;
            }
        }
        break;
    }
    s.menu->SetFilterPlaceholder(l10n::Get(l10n::StringId::TabMenuSearch));
    RefreshStarredViews(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowCuratedItemMenu(AppState& s, const std::wstring& path,
                                bool recent, POINT screen_pt) {
    if (path.empty() || !EnsureMenu(s)) return;
    constexpr int kCustomColor = 30100;
    std::vector<ui::FluentMenuItem> items;
    ui::FluentMenuItem open;
    open.command = app::CmdOpen;
    open.text = l10n::Get(l10n::StringId::Open);
    open.glyph = L"\xE8A0";
    items.push_back(std::move(open));
    if (recent) {
        ui::FluentMenuItem remove;
        remove.command = app::CmdRemoveRecent;
        remove.text = l10n::Get(l10n::StringId::RemoveRecent);
        remove.glyph = L"\xE711";
        items.push_back(std::move(remove));
    } else {
        ui::FluentMenuItem badge;
        badge.command = app::CmdEditStarBadge;
        badge.text = l10n::Get(l10n::StringId::EditBadge);
        badge.glyph = L"\xE8D2";
        items.push_back(std::move(badge));
        const app::StarredItem* starred = s.places.FindStarred(path);
        const app::SidebarEntry* quick_access = QuickAccessEntryForPath(s, path);
        const auto* saved_badge = s.places.FindQuickAccessBadge(path);
        const uint32_t badge_rgb = starred ? starred->badge_rgb
            : saved_badge ? saved_badge->badge_rgb : quick_access ? quick_access->badge_rgb : 0x0078D4;
        const auto& palette = TagColorPalette(s);
        ui::FluentMenuItem colors;
        colors.command = app::CmdNone;
        colors.quick_swatches.reserve(palette.size());
        for (size_t i = 0; i < palette.size(); ++i) {
            ui::FluentMenuSwatch swatch;
            swatch.command = app::CmdTabColorBase + static_cast<int>(i);
            swatch.color = ui::HexColor(palette[i]);
            swatch.checked = badge_rgb == palette[i];
            colors.quick_swatches.push_back(std::move(swatch));
        }
        colors.separator_after = true;
        items.push_back(std::move(colors));
        ui::FluentMenuItem custom;
        custom.command = kCustomColor;
        custom.text = l10n::Get(l10n::StringId::CustomColor);
        custom.has_swatch = true;
        custom.swatch_color = ui::HexColor(badge_rgb);
        custom.separator_after = true;
        items.push_back(std::move(custom));
        if (starred) {
            ui::FluentMenuItem remove;
            remove.command = app::CmdRemoveStarred;
            remove.text = l10n::Get(l10n::StringId::Unstar);
            remove.glyph = L"\xE735";
            items.push_back(std::move(remove));
        }
    }
    const auto* favorite = s.places.FindStarred(path);
    const auto* recent_item = s.places.FindRecent(path);
    const bool known_folder = (favorite && favorite->kind == app::PlaceItemKind::Folder) ||
        (recent_item && recent_item->kind == app::PlaceItemKind::Folder) ||
        (!fs::IsVirtualPath(path) && QuickAccessEntryForPath(s, path));
    if (known_folder) AppendQuickAccessCommand(s, items, {path});
    items = app::ApplyBuiltinMenuPrefs(std::move(items), s.ctxMenuPrefs, app::BuiltinMenuSurface::Item);
    const int cmd = s.menu->TrackPopup(screen_pt, std::move(items));
    if (HandleQuickAccessCommand(s, cmd, known_folder ? std::vector<std::wstring>{path}
                                                                   : std::vector<std::wstring>{})) return;
    if (cmd == app::CmdOpen) {
        const DWORD attrs = GetFileAttributesW(path.c_str());
        const bool is_dir = attrs != INVALID_FILE_ATTRIBUTES &&
                            (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (is_dir) NavigateTo(s, path);
        else if (attrs != INVALID_FILE_ATTRIBUTES) {
            s.ops.OpenWith(path);
            RecordRecentOpen(s, path, app::PlaceItemKind::File);
        }
    } else if (cmd == app::CmdEditStarBadge) {
        ShowStarredBadgeEditor(s, path, screen_pt);
    } else if (cmd >= app::CmdTabColorBase &&
               cmd < app::CmdTabColorBase + static_cast<int>(TagColorPalette(s).size())) {
        const uint32_t color = TagColorPalette(s)[static_cast<size_t>(
            cmd - app::CmdTabColorBase)];
        if (auto* starred = s.places.FindStarred(path)) {
            s.places.SetStarredBadge(path, starred->badge, color);
            RefreshStarredViews(s);
        } else if (auto* quick_access = QuickAccessEntryForPath(s, path)) {
            const auto* saved_badge = s.places.FindQuickAccessBadge(path);
            s.places.SetQuickAccessBadge(path, saved_badge ? saved_badge->badge : quick_access->badge, color);
            quick_access->badge_rgb = color;
        }
    } else if (cmd == kCustomColor) {
        const app::StarredItem* starred = s.places.FindStarred(path);
        const app::SidebarEntry* quick_access = QuickAccessEntryForPath(s, path);
        const auto* saved_badge = s.places.FindQuickAccessBadge(path);
        uint32_t picked = starred ? starred->badge_rgb
            : saved_badge ? saved_badge->badge_rgb : quick_access ? quick_access->badge_rgb : 0x0078D4;
        if (ui::ColorPickerPopup::Pick(s.hwnd, &s.compositor, s.menu.get(),
                                       s.scale, screen_pt, picked, s.darkMode, picked)) {
            AppendCustomTagColor(s, picked);
            if (starred) {
                s.places.SetStarredBadge(path, starred->badge, picked);
                RefreshStarredViews(s);
            } else if (auto* quick = QuickAccessEntryForPath(s, path)) {
                const auto* saved = s.places.FindQuickAccessBadge(path);
                s.places.SetQuickAccessBadge(path, saved ? saved->badge : quick->badge, picked);
                quick->badge_rgb = picked;
            }
        }
    }
    if (cmd == app::CmdRemoveStarred) {
        if (s.places.IsStarred(path)) ToggleStarred(s, path);
    } else if (cmd == app::CmdRemoveRecent) {
        if (s.places.RemoveRecent(path)) RefreshRecentViews(s);
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

// Drop groups with no remaining members (after mass closes / leave operations).
void SetViewMode(AppState& s, ui::ViewMode mode, bool direct_manipulation) {
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    if (tab->FlatView()) ToggleFlatView(s);
    tab->pending_image_view = false;
    tab->view_mode_direct = direct_manipulation;
    if (!direct_manipulation) {
        s.viewWheelAccum = 0;
        s.viewWheelTab = nullptr;
    }
    if (s.appPrefs.folder_views.Set(tab->current_path, mode)) s.appPrefs.ScheduleSave(GetTickCount64());
    if (tab->view_mode == mode) return;
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    const auto before = BuildVm(s, false);
    const auto bounds = FocusedPaneRect(s);
    const auto& old_pane = before.pane;
    // An unselected list at its start is anchored to the viewport, including group headers.
    const bool at_start = !old_pane.selected_count && old_pane.scroll_x == 0.0f && old_pane.scroll_y == 0.0f;
    const auto anchor = old_pane.is_home || at_start ? app::ViewModeScrollAnchor{}
        : app::CaptureViewModeScrollAnchor(old_pane.view_mode,
            s.renderer.PaneListRect(old_pane, bounds), old_pane.ViewIndex(tab->selected_index),
            s.renderer.VisibleRangeInPane(old_pane, bounds),
            [&](int view) { return s.renderer.ItemRectInPane(old_pane, bounds, view); },
            [&](int view) { return old_pane.SourceIndex(view); });
    tab->view_mode = mode;
    tab->file_groups.Reset();
    ++tab->view_mode_revision;
    ++tab->view_generation;
    tab->scroll_x = 0.0f;
    tab->scroll_y = 0.0f;
    CancelScrollAnimation(s);
    s.horizontalScrollMotion.Reset();
    if (anchor.source_index >= 0) {
        const auto after = BuildVm(s, false);
        const auto& pane = after.pane;
        const int view = pane.ViewIndex(anchor.source_index);
        if (view >= 0 && view < static_cast<int>(pane.EntryCount())) {
            const auto scroll = app::RestoreViewModeScrollAnchor(anchor, mode,
                s.renderer.PaneListRect(pane, bounds), s.renderer.ItemRectInPane(pane, bounds, view),
                s.renderer.MaxScrollXForPane(pane, bounds), s.renderer.MaxScrollForPane(pane, bounds));
            tab->scroll_x = scroll.x;
            tab->scroll_y = scroll.y;
        }
    }
    s.scrollTargetY = tab->scroll_y;
    PostMessageW(s.hwnd, WM_GIT_STATUS_CHANGED, 0, 0);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowViewDropdown(AppState& s, int pane_index) {
    if (!EnsureMenu(s)) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    const ui::WindowViewModel vm = BuildVm(s);
    D2D1_RECT_F paneRect = s.renderer.ContentRect(
        static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height()));
    if (pane_index >= 0 && pane_index < static_cast<int>(vm.pane_slots.size()))
        paneRect = vm.pane_slots[static_cast<size_t>(pane_index)].rect;
    float filterExpand = 0.0f;
    if (app::Pane* p = PaneAtSlot(s, pane_index)) filterExpand = p->filter_expand;
    else if (s.pane) filterExpand = s.pane->filter_expand;
    const D2D1_RECT_F button = s.renderer.PaneViewButtonRect(paneRect, filterExpand);
    POINT anchor{ static_cast<LONG>(button.left), static_cast<LONG>(button.bottom) };
    ClientToScreen(s.hwnd, &anchor);
    const auto flat_view = fs::SupportsFlatListing(tab->current_path)
        ? std::optional<bool>(tab->FlatView()) : std::nullopt;
    SetMenuToggleRect(s, button);
    const auto view_items = [&] {
        return app::BuildViewMenu(tab->EffectiveViewMode(),
            flat_view ? std::optional<bool>(tab->FlatView()) : std::nullopt, s.showTerminalPanel);
    };
    const auto choose_view = [&](int command) {
        const auto mode = ViewModeCommand(command);
        if (!mode || ActiveTab(s) != tab) return false;
        if (tab->EffectiveViewMode() == *mode && !tab->FlatView() && !tab->pending_image_view) return true;
        SetViewMode(s, *mode);
        if (!s.menu->ReplaceItems(view_items())) {
            s.menu->RequestDismiss();
        }
        return true;
    };
    const int cmd = s.menu->TrackToolbarPopup(anchor, view_items(), {}, choose_view);
    if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
}

void ShowSortDropdown(AppState& s) {
    if (!EnsureMenu(s)) return;
    auto* tab = ActiveTab(s);
    if (!tab) return;
    std::wstring kind;
    app::ParsePulsePath(tab->current_path, &kind, nullptr);
    app::BackgroundViewOptions options;
    options.sort_column = tab->sort_column;
    options.sort_direction = tab->sort_direction;
    options.secondary_sort = tab->secondary_sort;
    options.folder_sort = s.appPrefs.folder_sort_mode;
    options.can_sort = kind != L"starred" && kind != L"recent";
    options.indexed_search = (kind == L"search" || kind == L"saved-search") && !tab->content_results;
    options.show_path = tab->FlatView() || kind == L"search" || kind == L"saved-search" || kind == L"recycle";
    if (tab->FlatView()) options.flat_view = true;
    const float width = static_cast<float>(s.compositor.Width());
    const float left = s.renderer.EffectiveSidebarWidth(width);
    const auto layout = ui::MakeToolbarLayout(width,s.scale,s.renderer.ToolbarTop(),s.renderer.Margin(),
        s.renderer.NewButtonWidthPx(width-left < 600*s.scale),left,(s.pane ? s.pane->filter_expand : 0.0f),
        IsArchiveView(tab->current_path),s.renderer.EmptyRecycleButtonWidthPx(IsRecycleTab(tab)),s.appPrefs.toolbar_order);
    POINT anchor{static_cast<LONG>(layout.sort.left),static_cast<LONG>(layout.sort.bottom)};
    ClientToScreen(s.hwnd,&anchor);
    auto items = app::BuildSortMenu(options);
    RECT toggle{static_cast<LONG>(layout.sort.left), static_cast<LONG>(layout.sort.top),
        static_cast<LONG>(layout.sort.right), static_cast<LONG>(layout.sort.bottom)};
    MapWindowPoints(s.hwnd, nullptr, reinterpret_cast<POINT*>(&toggle), 2);
    s.menu->SetToggleRect(toggle);
    const int cmd = s.menu->TrackToolbarPopup(anchor, items);
    if (cmd != app::CmdNone) DispatchMenuCommand(s,cmd);
}

void ShowGroupDropdown(AppState& s) {
    auto* tab = ActiveTab(s);
    if (!tab || tab->current_path.empty() || fs::IsVirtualPath(tab->current_path) ||
        IsArchiveView(tab->current_path) || !EnsureMenu(s)) return;
    const float width = static_cast<float>(s.compositor.Width());
    const float left = s.renderer.EffectiveSidebarWidth(width);
    const auto layout = ui::MakeToolbarLayout(width,s.scale,s.renderer.ToolbarTop(),s.renderer.Margin(),
        s.renderer.NewButtonWidthPx(width-left < 600*s.scale),left,(s.pane ? s.pane->filter_expand : 0.0f),false,0.0f,s.appPrefs.toolbar_order);
    POINT anchor{static_cast<LONG>(layout.group.left),static_cast<LONG>(layout.group.bottom)};
    ClientToScreen(s.hwnd,&anchor);
    const auto items = app::BuildGroupingMenu(tab->group_mode, tab->group_direction, true, FileGroupCollapseState(s));
    RECT toggle{static_cast<LONG>(layout.group.left), static_cast<LONG>(layout.group.top),
        static_cast<LONG>(layout.group.right), static_cast<LONG>(layout.group.bottom)};
    MapWindowPoints(s.hwnd, nullptr, reinterpret_cast<POINT*>(&toggle), 2);
    s.menu->SetToggleRect(toggle);
    const int cmd = s.menu->TrackToolbarPopup(anchor,items);
    if (cmd != app::CmdNone) DispatchMenuCommand(s,cmd);
}

void ShowToolbarMore(AppState& s) {
    if (!EnsureMenu(s)) return;
    auto* tab=ActiveTab(s);
    if (!tab) return;
    const float width=static_cast<float>(s.compositor.Width());
    const float left=s.renderer.EffectiveSidebarWidth(width);
    const auto command_context = BuildCommandContext(s);
    const auto layout=ui::MakeToolbarLayout(width,s.scale,s.renderer.ToolbarTop(),s.renderer.Margin(),
        s.renderer.NewButtonWidthPx(width-left < 600*s.scale),left,s.pane ? s.pane->filter_expand : 0.0f,
        IsArchiveView(tab->current_path),s.renderer.EmptyRecycleButtonWidthPx(IsRecycleTab(tab)),s.appPrefs.toolbar_order);
    if (!layout.has_overflow) { ShowCommandCustomization(s); return; }
    auto items = app::BuildToolbarOverflowMenu(s.appPrefs.toolbar_order, layout, command_context,
        static_cast<int>(LayoutOf(s)), s.appPrefs.toolbar_programs);
    const auto append_context = [&](ui::FluentMenuItem item) {
        if (items.size() > 1) items[items.size() - 2].separator_after = false;
        item.separator_after = true;
        items.insert(items.end() - 1, std::move(item));
    };
    if (IsArchiveView(tab->current_path)) {
        const auto append_missing = [&](const D2D1_RECT_F& bounds, int command, bool enabled) {
            if (bounds.right <= bounds.left) append_context(ArchiveMenuItem(command, enabled));
        };
        const bool selected = tab->SelectedCount() > 0;
        append_missing(layout.extract, app::CmdExtract, selected);
        append_missing(layout.extract_all, app::CmdExtractAll, !tab->loading);
        append_missing(layout.archive_add, app::CmdArchiveAdd, CanEditArchive(*tab));
        append_missing(layout.archive_delete, app::CmdArchiveDelete, selected && CanEditArchive(*tab));
        append_context(ArchiveMenuItem(app::CmdArchiveTest, !tab->loading));
    }
    if (IsRecycleTab(tab) && layout.empty_recycle.right <= layout.empty_recycle.left) {
        const bool can_empty = !tab->loading && (!s.recycle_info.valid || s.recycle_info.items > 0);
        auto recycle_items = app::BuildRecycleBackgroundMenu(false, {}, can_empty);
        append_context(std::move(recycle_items.front()));
    }
    POINT anchor{static_cast<LONG>(layout.overflow.left),static_cast<LONG>(layout.overflow.bottom)};
    ClientToScreen(s.hwnd,&anchor);
    SetMenuToggleRect(s, layout.overflow);
    auto& icons = s.renderer.Caches().icons;
    HWND icon_window = nullptr;
    ui::FluentMenu::PathIconProvider path_icon;
    if (std::ranges::any_of(items, [](const auto& item) { return !item.icon_path.empty(); })) {
        path_icon = [&](HWND window, const std::wstring& path, float size) {
            if (!icon_window) {
                icon_window = window;
                icons.AddNotifyWindow(window);
            }
            icons.SetDeviceContext(s.compositor.Dc());
            icons.SetScale(s.scale);
            return icons.BitmapFor(path, path, false, FILE_ATTRIBUTE_NORMAL, size);
        };
    }
    const int cmd=s.menu->TrackToolbarPopup(anchor,std::move(items),std::move(path_icon));
    if (icon_window) icons.RemoveNotifyWindow(icon_window);
    if (cmd!=app::CmdNone) DispatchMenuCommand(s,cmd);
}

void ShowToolbarContextMenu(AppState& s, POINT screen_pt, int command) {
    if (!EnsureMenu(s)) return;
    const bool removable = std::find(s.appPrefs.toolbar_order.begin(), s.appPrefs.toolbar_order.end(), command)
        != s.appPrefs.toolbar_order.end();
    s.menu->SetTheme(s.darkMode, s.accentColor);
    const int choice = s.menu->TrackToolbarPopup(screen_pt, app::BuildToolbarContextMenu(removable));
    if (choice == app::kUnpinToolbarItem && removable) {
        const auto previous = s.appPrefs.toolbar_order;
        const auto previous_programs = s.appPrefs.toolbar_programs;
        std::erase(s.appPrefs.toolbar_order, command);
        std::erase_if(s.appPrefs.toolbar_programs, [=](const auto& program) { return program.command == command; });
        if (!s.appPrefs.Save()) {
            s.appPrefs.toolbar_order = previous;
            s.appPrefs.toolbar_programs = previous_programs;
            s.notification_toast.ShowError(s.hwnd, l10n::Get(l10n::StringId::CustomizeCommands),
                l10n::Pick(L"无法保存工具栏设置。", L"Unable to save toolbar settings."));
            return;
        }
        s.core.windows.ForEach([](HWND hwnd, AppState&) { InvalidateRect(hwnd, nullptr, FALSE); });
    } else if (choice == app::CmdCustomizeCommands) ShowCommandCustomization(s);
}

void ShowAdvancedSearch(AppState& s, bool require_scope) {
    app::Tab* tab = ActiveTab(s);
    std::wstring current;
    if (tab && !tab->current_path.empty() && !fs::IsVirtualPath(tab->current_path))
        current = path::StripExtendedPathPrefix(tab->current_path);
    std::wstring rest;
    if (tab) {
        std::wstring kind;
        app::ParsePulsePath(tab->current_path, &kind, &rest);
        if (kind != L"search") rest.clear();
    }
    app::AdvancedSearchSpec spec = app::ParseSearchQuery(rest, current);
    if (spec.location == app::LocationScope::Indexed && !current.empty() &&
        (require_scope || rest.empty()))
        spec.location = app::LocationScope::CurrentFolder;
    const auto result = ui::ShowAdvancedSearchDialog(s.hwnd, spec, s.darkMode, s.accentColor,
        [&](HWND owner, std::wstring& path) {
            ui::FilePickerSpec picker;
            picker.mode = ui::PickerMode::Folder;
            picker.title = l10n::Get(l10n::StringId::AdvSearchBrowse);
            return PickPulsePath(s, owner, std::move(picker), path);
        });
    if (result.accepted)
        NavigateTo(s, app::MakeSearchPath(result.query));
}

void ShowSearchFilterMenu(AppState& s, int chip, RECT control_rect) {
    if (chip >= 3) {
        ShowAdvancedSearch(s, false);
        return;
    }
    if (!EnsureMenu(s)) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab) return;
    std::wstring kind, rest;
    app::ParsePulsePath(tab->current_path, &kind, &rest);
    if (kind != L"search") return;
    app::AdvancedSearchSpec spec = app::ParseSearchQuery(rest, {});
    constexpr int kTypeCustomCmd = 9;
    std::vector<ui::FluentMenuItem> items;
    auto add = [&](int cmd, const std::wstring& text, bool checked) {
        ui::FluentMenuItem item;
        item.command = cmd;
        item.text = text;
        item.checked = checked;
        items.push_back(std::move(item));
    };
    if (chip == 0) {
        struct Row { int cmd; l10n::StringId id; index::SearchKind kind; };
        const Row rows[] = {
            {1, l10n::StringId::KindAny, index::SearchKind::Any},
            {2, l10n::StringId::KindFolder, index::SearchKind::Folder},
            {3, l10n::StringId::KindDocument, index::SearchKind::Document},
            {4, l10n::StringId::KindImage, index::SearchKind::Image},
            {5, l10n::StringId::KindVideo, index::SearchKind::Video},
            {6, l10n::StringId::KindAudio, index::SearchKind::Audio},
            {7, l10n::StringId::KindArchive, index::SearchKind::Archive},
            {8, l10n::StringId::KindCode, index::SearchKind::Code},
        };
        for (const auto& row : rows) {
            add(row.cmd, l10n::Get(row.id), spec.kind == row.kind);
        }
        add(kTypeCustomCmd, spec.custom_exts.empty()
            ? l10n::Get(l10n::StringId::KindCustom) : spec.custom_exts,
            spec.kind == index::SearchKind::Custom);
    } else {
        if (chip == 1) {
            add(1, l10n::Get(l10n::StringId::DateAny), spec.date == app::DatePreset::Any);
            add(2, l10n::Get(l10n::StringId::DateToday), spec.date == app::DatePreset::Today);
            add(3, l10n::Get(l10n::StringId::DateYesterday), spec.date == app::DatePreset::Yesterday);
            add(4, l10n::Get(l10n::StringId::DateThisWeek), spec.date == app::DatePreset::ThisWeek);
            add(5, l10n::Get(l10n::StringId::DateThisMonth), spec.date == app::DatePreset::ThisMonth);
            add(6, l10n::Get(l10n::StringId::DateThisYear), spec.date == app::DatePreset::ThisYear);
        } else {
            add(1, l10n::Get(l10n::StringId::SizeAny), spec.size == app::SizePreset::Any);
            add(2, l10n::Get(l10n::StringId::SizeEmpty), spec.size == app::SizePreset::Empty);
            add(3, l10n::Get(l10n::StringId::SizeLt1MB), spec.size == app::SizePreset::Lt1MB);
            add(4, l10n::Get(l10n::StringId::Size1To10MB), spec.size == app::SizePreset::From1To10MB);
            add(5, l10n::Get(l10n::StringId::SizeGt10MB), spec.size == app::SizePreset::Gt10MB);
        }
    }
    s.menu->SetTheme(s.darkMode, s.accentColor);
    const int cmd = s.menu->TrackDropdown(control_rect, std::move(items));
    if (chip == 0) {
        if (cmd == kTypeCustomCmd) {
            if (spec.custom_exts.empty()) {
                ShowAdvancedSearch(s, false);
                return;
            }
            spec.kind = index::SearchKind::Custom;
        } else if (cmd > 0) {
            spec.kind = static_cast<index::SearchKind>(cmd - 1);
            spec.custom_exts.clear();
        } else {
            return;
        }
    } else {
        if (cmd <= 0) return;
        if (chip == 1) spec.date = static_cast<app::DatePreset>(cmd - 1);
        else spec.size = static_cast<app::SizePreset>(cmd - 1);
    }
    NavigateTo(s, app::MakeSearchPath(app::CompileSearchQuery(spec)));
}

void ShowOmnibar(AppState& s, OmnibarMode mode) {
    // Editing a path is navigation, not a palette search with an empty-result row.
    if (mode == OmnibarMode::Path) {
        ShowAddressEditor(s);
        return;
    }
    if (!EnsureMenu(s)) return;
    if (s.addressEditing) HideAddressEditor(s, false);
    if (s.renameIndex >= 0) HideRenameOverlay(s, false);
    if (!s.tagRenameId.empty()) HideTagRenameOverlay(s, true);
    if (s.filterEditing) HideFilterEditor(s, true);

    std::wstring prefill;
    bool select_all = true;
    bool hover_first = true;
    if (mode == OmnibarMode::Command) {
        prefill = L">";
        select_all = false;
    }

    s.addressEditing = true;
    InvalidateRect(s.hwnd, nullptr, FALSE);

    D2D1_RECT_F addr = s.renderer.AddressBarRect(static_cast<float>(s.compositor.Width()));
    POINT tl{ static_cast<LONG>(std::lround(addr.left)),
              static_cast<LONG>(std::lround(addr.top)) };
    POINT br{ static_cast<LONG>(std::lround(addr.right)),
              static_cast<LONG>(std::lround(addr.bottom)) };
    ClientToScreen(s.hwnd, &tl);
    ClientToScreen(s.hwnd, &br);
    RECT anchor{ tl.x, tl.y, br.x, br.y };
    const float addr_w = std::max(1.0f, addr.right - addr.left);
    s.menu->SetAnchorRect(anchor);
    s.menu->SetFilterMinWidth(addr_w / std::max(0.01f, s.scale));
    s.menu->SetInitialFilterText(prefill);
    s.menu->SetSelectAllOnOpen(select_all);
    s.menu->SetHoverFirstOnOpen(hover_first);
    s.menu->SetFilterPlaceholder(l10n::Get(
        mode == OmnibarMode::Command ? l10n::StringId::OmnibarCommand :
        mode == OmnibarMode::Project ? l10n::StringId::OmnibarProject :
                                       l10n::StringId::OmnibarDefault));

    const bool project_only = mode == OmnibarMode::Project;
    auto rebuild = [&s, project_only](const std::wstring& query) {
        const auto parsed = app::ParseOmnibarQuery(query, project_only);
        s.paletteQuery = query;
        bool folders_only = parsed.kind == app::OmnibarQuery::Kind::Project;
        std::wstring prefix;
        if (parsed.kind == app::OmnibarQuery::Kind::Project) {
            folders_only = true;
            prefix = ProjectSearchRoot(s);
        }
        const bool run_search = parsed.kind != app::OmnibarQuery::Kind::Command &&
                                (!parsed.needle.empty() || project_only) &&
                                (parsed.kind == app::OmnibarQuery::Kind::Search ||
                                 !app::LooksLikeFilesystemPath(parsed.needle));
        const auto compiled = index::ParseQuery(parsed.needle);
        const std::wstring filename_needle = index::FilenameQueryText(parsed.needle);
        const bool skip_live = compiled.content.present() && filename_needle.empty() &&
                               compiled.path_prefix.empty() && !index::QueryHasExtFilter(compiled) &&
                               !index::QueryHasNameFilter(compiled) && !index::QueryHasFolderFilter(compiled);
        if (run_search && !skip_live) {
            const bool same = parsed.needle == s.paletteIssuedNeedle &&
                              prefix == s.paletteIssuedPrefix &&
                              folders_only == s.paletteIssuedFolders;
            if (!same) {
                s.paletteIssuedNeedle = parsed.needle;
                s.paletteIssuedPrefix = prefix;
                s.paletteIssuedFolders = folders_only;
                s.paletteHits.clear();
                s.paletteTotal = 0;
                s.paletteSearching = true;
                index::Query q;
                q.needle = filename_needle.empty() ? parsed.needle : filename_needle;
                q.path_prefix = prefix.empty() ? compiled.path_prefix : prefix;
                q.folders_only = folders_only;
                q.limit = 24;
                q.rank = true;
                s.paletteSearchId = ++s.nextIndexReq;
                DispatchIndexSearch(s, q, s.paletteSearchId);
            }
        } else {
            s.paletteSearchId = ++s.nextIndexReq; // Invalidate results from the previous mode.
            s.paletteIssuedNeedle.clear();
            s.paletteIssuedPrefix.clear();
            s.paletteIssuedFolders = false;
            s.paletteHits.clear();
            s.paletteTotal = 0;
            s.paletteSearching = false;
        }
        const std::wstring current = ActiveTab(s) ? ActiveTab(s)->current_path : L"";
        auto items = app::BuildCommandPalette(query, s.places.RecentFolderPaths(), s.paletteHits,
                                              project_only, s.paletteTotal, current, BuildCommandContext(s),
                                              s.places.display_aliases);
        if (s.paletteSearching) {
            ui::FluentMenuItem wait;
            wait.text = l10n::Get(l10n::StringId::Searching);
            wait.enabled = false;
            items.insert(items.begin(), std::move(wait));
        }
        if (items.empty()) {
            ui::FluentMenuItem none;
            none.text = l10n::Get(query.empty()
                ? l10n::StringId::SearchInputPrompt : l10n::StringId::NoMatches);
            none.enabled = false;
            items.push_back(std::move(none));
        }
        return items;
    };

    POINT pt{ tl.x, br.y };
    const int cmd = s.menu->TrackPopup(pt, rebuild(prefill), rebuild, false);
    s.paletteSearchId = ++s.nextIndexReq;
    s.paletteSearching = false;
    s.paletteIssuedNeedle.clear();
    s.addressEditing = false;
    InvalidateRect(s.hwnd, nullptr, FALSE);
    if (cmd != app::CmdNone) {
        DispatchMenuCommand(s, cmd);
        return;
    }
    if (!s.menu->LastFilterCommitted()) return;
    const auto q = app::ParseOmnibarQuery(s.menu->LastFilterQuery(), project_only);
    if (q.kind == app::OmnibarQuery::Kind::Search) {
        if (!q.needle.empty()) {
            NavigateTo(s, app::MakeSearchPath(q.needle));
        }
        return;
    }
    if (q.kind == app::OmnibarQuery::Kind::Command) return;
    if (q.needle.empty()) return;
    std::wstring alias;
    if (ResolvePathAlias(s, q.needle, alias)) {
        if (!alias.empty()) NavigateTo(s, alias);
        return;
    }
    const std::wstring path = FormatAddressPath(q.needle);
    const DWORD attrs = GetFileAttributesW(path.c_str());
    if (app::LooksLikeFilesystemPath(q.needle) || attrs != INVALID_FILE_ATTRIBUTES)
        NavigateTo(s, path);
}
void ShowRecyclePlaceMenu(AppState& s, POINT screen_pt) {
    if (!EnsureMenu(s)) return;
    const bool can_empty = !s.recycle_info.valid || s.recycle_info.items > 0;
    const int cmd = s.menu->TrackPopup(screen_pt, app::BuildRecyclePlaceMenu(can_empty));
    if (cmd != app::CmdNone) DispatchMenuCommand(s, cmd);
}
void ApplyAppWindowChrome(AppState& s) {
    if (!s.hwnd) return;
    const auto effect = ui::WindowEffectFromId(s.appPrefs.window_effect);
    s.globalSearchWindow.SetAppearance(s.darkMode, effect, s.appPrefs.background_image, s.accentColor);
    // Any selected image takes over the window base: sampled as material for
    // Mica/Acrylic, drawn as-is when the effect is None.
    const bool sample_image = !s.appPrefs.background_image.empty();
    if (sample_image) {
        ui::ApplyWindowEffect(s.hwnd, ui::WindowEffect::None, s.darkMode);
        s.backdropActive = true;
        return;
    }
    s.backdropActive = ui::ApplyWindowEffect(s.hwnd, effect, s.darkMode);
}

bool PickImageFile(HWND owner, std::wstring& path) {
    auto* state = GetAppState(owner);
    if (!state) return false;
    ui::FilePickerSpec picker;
    picker.title = l10n::Get(l10n::StringId::TooltipChooseBackground);
    picker.filters = {{l10n::Get(l10n::StringId::Images), L"*.jpg;*.jpeg;*.png;*.bmp;*.webp;*.jfif"},
                      {l10n::Get(l10n::StringId::AllFiles), L"*.*"}};
    return PickPulsePath(*state, owner, std::move(picker), path);
}

bool PickFolder(HWND owner, std::wstring& path, const wchar_t* title) {
    auto* state = GetAppState(owner);
    if (!state) return false;
    ui::FilePickerSpec picker;
    picker.mode = ui::PickerMode::Folder;
    if (title) picker.title = title;
    picker.initial_path = path;
    return PickPulsePath(*state, owner, std::move(picker), path);
}

D2D1_COLOR_F ResolveAccentColor(const app::AppPrefs& prefs, bool dark) {
    uint32_t rgb = 0;
    if (app::ParseAccentRgb(prefs.accent_rgb, rgb))
        return ui::HexColor(rgb);
    return dark || prefs.accent_follow_system ? ui::GetAccentColor() : ui::HexColor(0x527D70);
}

void ApplyAccentFromPrefs(AppState& s) {
    s.accentColor = ResolveAccentColor(s.appPrefs, s.darkMode);
    s.globalSearchWindow.SetAppearance(s.darkMode, ui::WindowEffectFromId(s.appPrefs.window_effect),
        s.appPrefs.background_image, s.accentColor);
    s.quickPreview.SetAppearance(s.darkMode, ui::WindowEffectFromId(s.appPrefs.window_effect), s.accentColor);
    if (s.text_diff) s.text_diff->SetAppearance(s.darkMode,
        ui::WindowEffectFromId(s.appPrefs.window_effect), s.accentColor);
    if (s.menu) s.menu->SetTheme(s.darkMode, s.accentColor);
    if (s.operationWindow) s.operationWindow->SetTheme(s.darkMode, s.accentColor);
    UpdateOperationCenterTheme(s);
}

namespace {

bool QuickPreviewItemAt(AppState& s, const app::Tab& tab, int index, ui::QuickPreviewItem& item) {
    if (!tab.snapshot || index < 0 || index >= static_cast<int>(tab.EntryCount())) return false;
    const fs::DirEntry& entry = tab.EntryAt(static_cast<size_t>(index));
    if (entry.is_dir || entry.pc_device || fs::IsDevicePath(entry.full_path)) return false;
    item.path = EntryFullPath(tab, index);
    item.name = entry.name;
    item.attrs = entry.attrs;
    item.size = entry.size;
    item.modified = (static_cast<uint64_t>(entry.mtime.dwHighDateTime) << 32) |
                    entry.mtime.dwLowDateTime;
    if (item.path.empty()) return false;
    item.starred = s.places.IsStarred(item.path);
    item.identity = entry.identity;
    item.read_only = IsRecycleTab(&tab) || tab.net_readonly;
    return true;
}

// Row of the previewed entry in the focused tab, or -1 once it is gone.
// Names are compared first so the full-path build only runs on candidates.
int QuickPreviewEntryIndex(const app::Tab& tab, const ui::QuickPreviewItem& item) {
    if (!tab.snapshot || item.path.empty()) return -1;
    if (tab.selected_index >= 0 && EntryFullPath(tab, tab.selected_index) == item.path)
        return tab.selected_index;
    const int count = static_cast<int>(tab.EntryCount());
    for (int i = 0; i < count; ++i) {
        if (tab.EntryAt(static_cast<size_t>(i)).name != item.name) continue;
        if (EntryFullPath(tab, i) == item.path) return i;
    }
    return -1;
}

} // namespace

bool SelectedQuickPreviewItem(AppState& s, ui::QuickPreviewItem& item) {
    app::Tab* tab = ActiveTab(s);
    return tab && QuickPreviewItemAt(s, *tab, tab->selected_index, item);
}

void EnsureQuickPreviewWindow(AppState& s) {
    if (s.quickPreview.hwnd() || s.exit_requested || s.ui_schedule.stopped || !s.hwnd) return;
    using Action = ui::QuickPreviewAction;
    static constexpr struct { int command; Action action; } bindings[] = {
        {app::CmdCut, Action::Cut}, {app::CmdCopy, Action::Copy}, {app::CmdCopyPath, Action::CopyPath},
        {app::CmdRename, Action::Rename}, {app::CmdDelete, Action::Delete},
        {app::CmdDeletePermanently, Action::DeletePermanently}, {app::CmdProperties, Action::Properties}
    };
    s.quickPreview.SetShortcuts([](unsigned key, bool ctrl, bool shift, bool alt) {
        const int command = app::LookupCommandShortcut(key, ctrl, shift, alt);
        for (const auto& binding : bindings)
            if (binding.command == command) return binding.action;
        return Action::None;
    }, [](Action action) {
        for (const auto& binding : bindings)
            if (binding.action == action) return app::CommandShortcutText(app::EffectiveCommandShortcut(binding.command));
        return std::wstring{};
    });
    s.quickPreview.Initialize(s.hwnd, WM_QUICK_PREVIEW_NAVIGATE,
        WM_QUICK_PREVIEW_COMMAND, s.renderer.SharedThumbnailCache());
}

void ToggleQuickPreview(AppState& s) {
    if (s.quickPreview.visible()) {
        s.quickPreview.Close();
        return;
    }
    if(DeferContentSelection(s,[](AppState& v){ToggleQuickPreview(v);},true)) return;
    ui::QuickPreviewItem item;
    if (SelectedQuickPreviewItem(s, item)) {
        EnsureQuickPreviewWindow(s);
        const auto effect = s.appPrefs.background_image.empty()
            ? ui::WindowEffectFromId(s.appPrefs.window_effect)
            : ui::WindowEffect::None;
        s.quickPreview.Show(item, s.darkMode, effect, s.safeMode);
    }
}

void NavigateQuickPreview(AppState& s, int direction) {
    app::Tab* tab = ActiveTab(s);
    if (!tab || !s.quickPreview.visible()) return;
    const ui::WindowViewModel vm = BuildVm(s);
    const int count = static_cast<int>(vm.pane.EntryCount());
    const int step = direction < 0 ? -1 : 1;
    int view = vm.pane.ViewIndex(tab->selected_index);
    ui::QuickPreviewItem item;
    if (view < 0 || !QuickPreviewItemAt(s, *tab, tab->selected_index, item))
        view = vm.pane.ViewIndex(QuickPreviewEntryIndex(*tab, s.quickPreview.item()));
    if (view < 0) view = step < 0 ? count : -1;
    for (view += step; view >= 0 && view < count; view += step) {
        const int index = vm.pane.SourceIndex(view);
        if (!QuickPreviewItemAt(s, *tab, index, item)) continue;
        tab->MoveFocus(index, false);
        EnsureRowVisible(s, *tab, tab->selected_index);
        auto update = [](AppState& v) {
            ui::QuickPreviewItem selected;
            if (v.quickPreview.visible() && SelectedQuickPreviewItem(v, selected))
                v.quickPreview.Update(selected);
        };
        if (!DeferContentSelection(s, update, true)) update(s);
        InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
}

void HandleQuickPreviewCommand(AppState& s, ui::QuickPreviewAction action, uint64_t generation) {
    if (!s.quickPreview.visible() || generation != s.quickPreview.generation()) return;
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot) return;
    // Verbs act on the previewed entry only: re-focus it in case the list
    // selection drifted while the preview window owned the keyboard.
    const ui::QuickPreviewItem shown = s.quickPreview.item();
    const int index = QuickPreviewEntryIndex(*tab, shown);
    if (index < 0) return;
    const auto& target = tab->EntryAt(static_cast<size_t>(index));
    if (shown.identity != target.identity) return;
    if (!shown.identity.Valid()) {
        const auto modified = (static_cast<uint64_t>(target.mtime.dwHighDateTime) << 32) | target.mtime.dwLowDateTime;
        if (shown.size != target.size || shown.modified != modified) return;
    }
    const bool permanent = action == ui::QuickPreviewAction::DeletePermanently;
    if (permanent || action == ui::QuickPreviewAction::Delete) {
        // Capture a request-scoped target before SelectOnly or a global anchor.
        // Refusal leaves the list selection, preview and keeper state untouched.
        if (tab->net_readonly || shown.read_only) return;
        ops::OpRequest request;
        request.type = permanent || IsRecycleTab(tab) ? ops::OpType::RealDelete : ops::OpType::RecycleDelete;
        request.delete_origin = ops::DeleteOrigin::Preview;
        const std::wstring root = IsRecycleTab(tab) ? target.recycle_path : shown.path;
        if (root.empty()) return;
        request.sources = {root};
        request.delete_identities = {shown.identity};
        request.delete_targets.push_back({shown.path, {root}, IsRecycleTab(tab)});
        const auto vm = BuildVm(s);
        const uint64_t task = s.ops.Submit(std::move(request));
        s.previewDeleteIntent = AppState::PreviewDeleteIntent{task, tab, tab->view_generation,
            tab->current_path, shown.path, vm.pane.ViewIndex(index), false};
        return;
    }
    if (index != tab->selected_index || tab->SelectedCount() != 1) {
        tab->SelectOnly(index);
        EnsureRowVisible(s, *tab, index);
    }
    switch (action) {
    case ui::QuickPreviewAction::Open: OpenSelected(s); break;
    case ui::QuickPreviewAction::Cut: CollectToTray(s, true); break;
    case ui::QuickPreviewAction::Copy: CollectToTray(s, false); break;
    case ui::QuickPreviewAction::CopyPath: CopySelectedPath(s); break;
    case ui::QuickPreviewAction::ToggleStar: {
        const fs::DirEntry& entry = tab->EntryAt(static_cast<size_t>(index));
        ToggleStarred(s, shown.path, entry.is_dir ? app::PlaceItemKind::Folder
                                                  : app::PlaceItemKind::File);
        s.quickPreview.SetStarred(s.places.IsStarred(shown.path));
        break;
    }
    case ui::QuickPreviewAction::Rename:
        // The rename editor is hosted by the main window; hand focus back first.
        s.quickPreview.Close();
        ShowRenameOverlay(s);
        break;
    case ui::QuickPreviewAction::Delete:
    case ui::QuickPreviewAction::DeletePermanently: break; // Explicit adapter above.
    case ui::QuickPreviewAction::Properties:
        DispatchMenuCommand(s, app::CmdProperties);
        break;
    default:
        break;
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void SyncQuickPreview(AppState& s) {
    if (!s.quickPreview.visible()) {
        s.quickPreviewAnchorView = -1;
        s.previewDeleteIntent.reset();
        return;
    }
    app::Tab* tab = ActiveTab(s);
    if (!tab || !tab->snapshot || tab->loading) return;
    const ui::QuickPreviewItem shown = s.quickPreview.item();
    if (s.previewDeleteIntent && (s.previewDeleteIntent->tab != tab ||
        s.previewDeleteIntent->tab_path != tab->current_path ||
        s.previewDeleteIntent->view_generation != tab->view_generation ||
        s.previewDeleteIntent->shown_path != shown.path)) s.previewDeleteIntent.reset();
    const int index = QuickPreviewEntryIndex(*tab, shown);
    if (index >= 0) {
        s.quickPreviewAnchorView = -1;
        ui::QuickPreviewItem fresh;
        if (!QuickPreviewItemAt(s, *tab, index, fresh)) return;
        if (fresh.identity != shown.identity || fresh.read_only != shown.read_only ||
            fresh.modified != shown.modified || fresh.size != shown.size ||
            fresh.attrs != shown.attrs) {
            s.quickPreview.Update(fresh);  // content changed on disk: reload
        } else {
            s.quickPreview.SetStarred(fresh.starred);
        }
        return;
    }
    // The previewed entry left the listing. After an in-preview delete step
    // to the nearest remaining file at the same view row; otherwise close.
    // A watcher may precede DONE. Do not consume the anchor before the exact
    // task reports successful deletion; DONE-before-watcher works as well.
    if (s.previewDeleteIntent && !s.previewDeleteIntent->succeeded) return;
    const int anchor = s.previewDeleteIntent ? s.previewDeleteIntent->view_row : s.quickPreviewAnchorView;
    s.previewDeleteIntent.reset();
    s.quickPreviewAnchorView = -1;
    if (anchor >= 0) {
        const ui::WindowViewModel vm = BuildVm(s);
        const int count = static_cast<int>(vm.pane.EntryCount());
        if (count > 0) {
            const int start = std::clamp(anchor, 0, count - 1);
            const auto try_row = [&](int view) {
                ui::QuickPreviewItem next;
                const int source = vm.pane.SourceIndex(view);
                if (!QuickPreviewItemAt(s, *tab, source, next)) return false;
                tab->SelectOnly(source);
                EnsureRowVisible(s, *tab, source);
                s.quickPreview.Update(next);
                InvalidateRect(s.hwnd, nullptr, FALSE);
                return true;
            };
            for (int view = start; view < count; ++view) if (try_row(view)) return;
            for (int view = start - 1; view >= 0; --view) if (try_row(view)) return;
        }
    }
    s.quickPreview.Close();
}

void EnsureEditVisuals(AppState& s);

static void ApplyWindowSettingsEffects(AppState& s, app::SettingsEffect effects) {
    if (app::HasEffect(effects, app::SettingsEffect::WindowSizeLock))
        s.window_size_lock.Sync(s.hwnd, s.appPrefs.lock_window_size);
    if (app::HasEffect(effects, app::SettingsEffect::FileVisibility)) {
        ForEachPane(s, [&](app::Pane& pane) {
            if (auto* tab = pane.ActiveTab()) {
                tab->SetShowHiddenFiles(s.appPrefs.show_hidden_files);
                tab->SetShowProtectedOsFiles(s.appPrefs.show_protected_os_files);
            }
        });
        s.scrollTargetY = 0.0f;
        s.tagAdsLastSnapshot = nullptr;
    }
    if (app::HasEffect(effects, app::SettingsEffect::ChangeTracking))
        ApplyChangeTrackingSettings(s);
    if (app::HasEffect(effects, app::SettingsEffect::Accent))
        ApplyAccentFromPrefs(s);
    if (app::HasEffect(effects, app::SettingsEffect::WindowMaterial)) {
        s.renderer.InvalidateWallpaper();
        ApplyAppWindowChrome(s);
    }
    if (app::HasEffect(effects, app::SettingsEffect::RowHeight))
        s.renderer.SetRowHeightDip(static_cast<float>(s.appPrefs.row_height));
    if (app::HasEffect(effects, app::SettingsEffect::ListStyle))
        s.renderer.SetListStyle(s.appPrefs.list_smart_date, s.appPrefs.list_zebra_rows,
                                s.appPrefs.list_size_bar);
    if (app::HasEffect(effects, app::SettingsEffect::FolderSizes)) {
        auto vm = BuildVm(s, false);
        PrepareFolderSizes(s, vm);
    }
    if (app::HasEffect(effects, app::SettingsEffect::FolderSort)) {
        // Cached snapshots hold the previous order; drop and re-sort what is visible.
        for (const auto& path : VisibleFolderPaths(s)) {
            s.store.MarkDirty(path);
            RefreshPath(s, path, RefreshReason::Explicit);
        }
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
    if (app::HasEffect(effects, app::SettingsEffect::StagingTray)) {
        s.dropTray = false;
        s.sidebarScroll = 0.0f;
        PumpClipboardAvailability(s, GetTickCount64());
    }
    if (app::HasEffect(effects, app::SettingsEffect::TrayVisibility) &&
        (!s.core.global_ui_owner || s.core.global_ui_owner == s.hwnd))
        s.tray_controller.SetVisible(s.appPrefs.keep_running_on_close || s.appPrefs.global_search_enabled);
    if (app::HasEffect(effects, app::SettingsEffect::GlobalSearch))
        ApplyGlobalSearchSettings(s);
    if (app::HasEffect(effects, app::SettingsEffect::StatusBarPerformance))
        s.showFps = s.forceStatusPerformance || s.appPrefs.show_status_performance;
    if (app::HasEffect(effects, app::SettingsEffect::Language)) {
        RefreshSidebarModel(s);
        s.compositor.RecreateTextFormats(s.scale);
        s.renderer.InvalidateTypography();
        if (s.editFont) {
            DeleteObject(s.editFont);
            s.editFont = nullptr;
        }
        EnsureEditVisuals(s);
        if (s.hwndAddressEdit)
            SendMessageW(s.hwndAddressEdit, WM_SETFONT, reinterpret_cast<WPARAM>(s.editFont), TRUE);
        if (s.hwndRenameEdit)
            SendMessageW(s.hwndRenameEdit, WM_SETFONT, reinterpret_cast<WPARAM>(s.editFont), TRUE);
        if (s.hwndTagRenameEdit)
            SendMessageW(s.hwndTagRenameEdit, WM_SETFONT, reinterpret_cast<WPARAM>(s.editFont), TRUE);
        if (s.hwndFilterEdit)
            SendMessageW(s.hwndFilterEdit, WM_SETFONT, reinterpret_cast<WPARAM>(s.editFont), TRUE);
        if (s.pane) {
            ForEachPane(s, [&](app::Pane& pane) {
                if (IsSettingsTab(pane.ActiveTab()))
                    pane.ActiveTab()->virtual_title = l10n::Get(l10n::StringId::Settings);
            });
        }
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ApplySettingsEffects(AppState& s, app::SettingsEffect effects) {
    if (app::HasEffect(effects, app::SettingsEffect::TextRendering))
        ui::typography::SetTextRenderMode(static_cast<ui::typography::TextRenderMode>(s.appPrefs.text_render));
    if (app::HasEffect(effects, app::SettingsEffect::Language)) {
        l10n::SetLanguage(s.appPrefs.language);
        ui::typography::InvalidateCaches();
    }
    if (s.core.windows.Count() == 0) {
        ApplyWindowSettingsEffects(s, effects);
        return;
    }
    s.core.windows.ForEach([&](HWND, AppState& window) {
        if (!window.exit_requested) ApplyWindowSettingsEffects(window, effects);
    });
}

app::SettingsTaskCompletion SettingsCompletion(HWND hwnd) {
    return [hwnd](app::SettingsTaskResult result) {
        auto* message = new app::SettingsTaskResult(std::move(result));
        if (!PostMessageW(hwnd, WM_SETTINGS_TASK_RESULT, 0,
                          reinterpret_cast<LPARAM>(message))) delete message;
    };
}
void ToggleTheme(AppState& s) {
    SetThemeMode(s, s.darkMode ? 1 : 2);
}
static void ApplyWindowThemeMode(AppState& s) {
    if (s.shot.active)
        s.themeOverride = s.appPrefs.theme_mode == 1 ? ui::ThemeMode::Light :
            s.appPrefs.theme_mode == 2 ? ui::ThemeMode::Dark : ui::ThemeMode::Auto;
    s.darkMode = ui::ShouldUseDarkMode(s.EffectiveThemeMode());
    ApplyAccentFromPrefs(s);
    ApplyAppWindowChrome(s);
    if (s.editBrush) {
        DeleteObject(s.editBrush);
        s.editBrush = nullptr;
    }
    EnsureEditVisuals(s);
    if (s.hwndAddressEdit) InvalidateRect(s.hwndAddressEdit, nullptr, TRUE);
    if (s.hwndRenameEdit) InvalidateRect(s.hwndRenameEdit, nullptr, TRUE);
    if (s.hwndTagRenameEdit) InvalidateRect(s.hwndTagRenameEdit, nullptr, TRUE);
    if (s.hwndFilterEdit) InvalidateRect(s.hwndFilterEdit, nullptr, TRUE);
    if (s.operationWindow) s.operationWindow->SetTheme(s.darkMode, s.accentColor);
    UpdateOperationCenterTheme(s);
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void SetThemeMode(AppState& s, int mode) {
    s.appPrefs.theme_mode = std::clamp(mode, 0, 2);
    s.appPrefs.ScheduleSave(GetTickCount64());
    if (s.core.windows.Count() == 0) {
        ApplyWindowThemeMode(s);
        return;
    }
    s.core.windows.ForEach([](HWND, AppState& window) {
        if (!window.exit_requested) ApplyWindowThemeMode(window);
    });
}

} // namespace pulse
