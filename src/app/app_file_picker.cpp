// SPDX-License-Identifier: Apache-2.0
#include "../common/path_parent.h"
#include "app_file_picker.h"
#include "command_catalog.h"
#include "context_menu.h"
#include "shortcut_settings_ui.h"
#include "app_state.h"
#include "cloud_roots.h"
#include "file_picker_places.h"
#include "file_picker_tabs.h"
#include "link_resolve.h"
#include "../common/display_path.h"
#include "../common/known_folder_labels.h"
#include "../fs/fs_enum.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <thread>

namespace pulse {

void app::ApplyFilePickerPreferences(ui::FilePickerSpec& spec, const AppPrefs& prefs) {
    // The bridge may run on a different thread. Snapshot bindings from its own preferences.
    const auto overrides = ShortcutBindingsFor(prefs);
    const auto bind = [&](ui::PickerCommand action, int command) {
        return ui::PickerBinding{action, EffectiveCommandShortcut(command, overrides)};
    };
    using P = ui::PickerCommand;
    spec.shortcuts.bindings = {
        bind(P::Cut, CmdCut),
        bind(P::Copy, CmdCopy),
        bind(P::Paste, CmdPaste),
        bind(P::Rename, CmdRename),
        bind(P::Recycle, CmdDelete),
        bind(P::Refresh, CmdRefresh),
        bind(P::NewFolder, CmdNewFolder),
        bind(P::NewFile, CmdNewFile),
        bind(P::CopyPath, CmdCopyPath),
        bind(P::Properties, CmdProperties),
        bind(P::Undo, CmdUndo),
        bind(P::SelectAll, CmdSelectAll),
        bind(P::HistoryBack, CmdBack),
        bind(P::NewFolder, CmdNewFolderAlternate),
        bind(P::Refresh, CmdRefreshAlternate),
    };
    spec.is_cloud_path = IsUnderCloudFilesRoot;
    spec.folder_sort = model::FolderSortModeFromInt(prefs.folder_sort_mode);
    spec.folder_view = [&views = prefs.folder_views](const std::wstring& path) {
        const auto* known = path::FindKnownFolderLabel(path, path::KnownFolderLabels());
        const auto sort = views.FindSort(path).value_or(
            DefaultFolderSort(known && known->label == l10n::StringId::Downloads));
        const auto group = views.FindGroup(path).value_or(FolderGroupPrefs{});
        return ui::PickerFolderView{
            views.Find(path).value_or(ui::ViewMode::Details), sort.column, sort.direction,
            group.mode, group.direction, views.FindColumns(path).value_or(std::array<float, 4>{}),
            views.FindColumnLayout(path).value_or(model::DetailsColumnPrefs{}), sort.secondary};
    };
}

namespace {
void ConfigureAppPicker(AppState& state, HWND owner, ui::FilePickerSpec& spec) {
    spec.modal_owner = true;
    spec.visibility = {state.appPrefs.show_hidden_files, state.appPrefs.show_protected_os_files};
    spec.verify_copies = state.appPrefs.verify_copies;
    spec.zebra_rows = state.appPrefs.list_zebra_rows;
    app::ApplyFilePickerPreferences(spec, state.appPrefs);
    spec.load_places = [tabs = app::CollectPickerTabs(state)](const auto& cancelled) mutable {
        auto places = app::LoadFilePickerPlaces(cancelled);
        places.open_tabs = std::move(tabs);
        return places;
    };
    spec.should_close = [owner] { return !IsWindow(owner); };
}
} // namespace

std::vector<std::wstring> PickArchiveInputs(AppState& state, HWND owner, const std::wstring& initial_path) {
    ui::FilePickerSpec spec;
    spec.title = l10n::Pick(L"添加到压缩包", L"Add to archive");
    spec.ok_button_label = l10n::Pick(L"添加", L"Add");
    spec.initial_path = initial_path;
    spec.allow_multiselect = true;
    spec.select_files_and_folders = true;
    ConfigureAppPicker(state, owner, spec);
    ui::FilePickerResult result;
    if (!ui::ShowFilePicker(owner, spec, state.darkMode, state.accentColor, result)) return {};
    return result.paths;
}

bool PickPulsePath(AppState& state, HWND owner, ui::FilePickerSpec spec, std::wstring& path,
                   const std::function<bool(const std::wstring&)>& validate, bool resolve_shortcut) {
    ConfigureAppPicker(state, owner, spec);

    // Typed paths can reference another drive or network location.
    std::future<std::wstring> pending;
    std::wstring selected_path;
    spec.begin_submit = [&](const ui::FilePickerResult& choice) {
        std::packaged_task<std::wstring()> check([mode = spec.mode, chosen = choice.paths.front(), validate,
                                                resolve_shortcut]() mutable {
            if (resolve_shortcut && mode == ui::PickerMode::Open &&
                _wcsicmp(std::filesystem::path(chosen).extension().c_str(), L".lnk") == 0) {
                fs::DirEntry shortcut;
                if (!app::ResolveLink(fs::NormalizePath(chosen), shortcut)) return std::wstring{};
                chosen = path::FriendlyPathText(shortcut.link_target.Get());
            }
            if (mode == ui::PickerMode::Save) {
                // The writer creates the new file exclusively after the dialog closes.
                const auto parent = pulse::path::ParentDirectory(chosen);
                const DWORD directory = GetFileAttributesW(fs::NormalizePath(parent.native()).c_str());
                if (directory == INVALID_FILE_ATTRIBUTES || !(directory & FILE_ATTRIBUTE_DIRECTORY) ||
                    (validate && !validate(chosen))) return std::wstring{};
                return chosen;
            }
            const DWORD attrs = GetFileAttributesW(fs::NormalizePath(chosen).c_str());
            if (attrs == INVALID_FILE_ATTRIBUTES ||
                ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) != (mode == ui::PickerMode::Folder) ||
                (validate && !validate(chosen))) return std::wstring{};
            return chosen;
        });
        pending = check.get_future();
        try { std::thread(std::move(check)).detach(); }
        catch (const std::system_error&) { pending = {}; return false; }
        return true;
    };
    spec.poll_submit = [&]() -> std::optional<ui::PickerSubmitReply> {
        if (!pending.valid() || pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return std::nullopt;
        try { selected_path = pending.get(); }
        catch (...) { return ui::PickerSubmitReply{false, true, {}}; }
        return ui::PickerSubmitReply{!selected_path.empty(), true, {}};
    };
    ui::FilePickerResult result;
    if (!ui::ShowFilePicker(owner, spec, state.darkMode, state.accentColor, result)) return false;
    path = std::move(selected_path);
    return true;
}

} // namespace pulse
