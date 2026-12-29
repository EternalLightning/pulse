// SPDX-License-Identifier: Apache-2.0
#include "../common/path_parent.h"
#include "archive_commands.h"
#include "about_info.h"
#include "app_file_picker.h"
#include "app_navigation.h"
#include "app_runtime.h"
#include "app_state.h"
#include "archive_compress_dialog.h"
#include "archive_dialog.h"
#include "archive_navigation.h"
#include "archive_operation_ui.h"
#include "context_menu.h"
#include "../common/path_utils.h"
#include "../ui/file_operation_dialog.h"
#include "../ui/input_dialog.h"
#include <algorithm>
#include <filesystem>
#include <mutex>

namespace pulse {
namespace {
namespace disk = std::filesystem;
using l10n::Get;
using l10n::Pick;
using l10n::StringId;
using namespace app;

COLORREF Accent(const AppState& state) {
    return RGB(static_cast<BYTE>(state.accentColor.r * 255), static_cast<BYTE>(state.accentColor.g * 255),
        static_cast<BYTE>(state.accentColor.b * 255));
}

template <typename Result, typename Work>
Result RunTask(AppState& state, const std::wstring& title, const std::wstring& path, Work work,
    bool show_failure = true) {
    struct Task {
        std::atomic_bool done{false}, cancel{false};
        std::mutex mutex;
        ops::ArchiveProgress progress;
        Result result;
    };
    auto task = std::make_shared<Task>();
    if (!state.worker.EnqueueIo([task, work = std::move(work)] {
        try {
            task->result = work(&task->cancel, [task](const ops::ArchiveProgress& progress) {
                std::lock_guard lock(task->mutex);
                task->progress = progress;
            });
        } catch (...) {
            task->result.error = Get(StringId::ArchiveProcessingFailed);
        }
        task->done.store(true, std::memory_order_release);
    })) {
        task->result.error = Get(StringId::ArchiveWorkerUnavailable);
        task->done.store(true, std::memory_order_release);
    }
    const std::shared_ptr<std::atomic_bool> cancel(task, &task->cancel);
    state.archive_operations.push_back({std::shared_ptr<std::atomic_bool>(task, &task->done), cancel});
    const HWND owner = state.hwnd;
    ShowArchiveProgressWindow(owner, state.darkMode, Accent(state), task->done, task->cancel, [&] {
        if (task->done.load(std::memory_order_acquire)) {
            const auto& result = task->result;
            ops::OpStatus status;
            const bool failed = result.outcome != ops::ArchiveOutcome::Success &&
                result.outcome != ops::ArchiveOutcome::Cancelled;
            status.phase = show_failure && failed ? ops::OpPhase::Failed : ops::OpPhase::Completed;
            status.summary = title;
            status.source_label = path;
            status.last_error = result.error.empty() ? Get(StringId::ArchiveProcessingFailed) : result.error;
            return status;
        }
        std::lock_guard lock(task->mutex);
        auto status = ArchiveOperationStatus(task->progress, path, {}, task->cancel.load());
        if (!task->cancel.load()) status.summary = title;
        status.current_item = task->progress.current_item;
        return status;
    });
    std::erase_if(state.archive_operations,
        [&](const AppState::ArchiveOperation& operation) { return operation.cancel == cancel; });
    if (state.exit_requested) PostMessageW(owner, WM_EXIT_READY, 0, 0);
    return std::move(task->result);
}

void Message(AppState& state, const std::wstring& title, const std::wstring& message,
    std::vector<ui::ConfirmDialogRow> rows = {}) {
    if (state.exit_requested || !IsWindow(state.hwnd)) return;
    ui::ConfirmDialogSpec spec;
    spec.title = title;
    spec.message = message;
    spec.confirm_text = Get(StringId::Close);
    spec.hide_cancel = true;
    spec.fit_to_work_area = true;
    spec.rows = std::move(rows);
    ui::ShowConfirmDialog(state.hwnd, spec, state.darkMode, state.accentColor);
}

void Compress(AppState& state, int command, const std::vector<std::wstring>& sources) {
    if (sources.empty()) return;
    const auto* tab = ActiveTab(state);
    const bool ordinary_folder = tab && !fs::IsVirtualPath(tab->current_path) &&
        !IsArchiveView(tab->current_path) && !tab->current_path.empty();
    const disk::path first(path::StripExtendedPathPrefix(sources.front()));
    const auto parent = ordinary_folder ? disk::path(path::StripExtendedPathPrefix(tab->current_path))
        : first.parent_path();
    if (first.filename().empty() || parent.empty()) return;
    const auto selected = tab ? tab->SelectedIndices() : std::vector<int>{};
    const bool selected_folder = selected.size() == 1 &&
        tab->EntryAt(static_cast<size_t>(selected.front())).is_dir;
    const auto name = sources.size() == 1 ? (selected_folder ? first.filename() : first.stem()).wstring()
        : parent.filename().wstring();
    ops::ArchiveCompressionOptions options;
    if (command == CmdArchiveCreate7z) options.format = ops::ArchiveFormat::SevenZip;
    const auto extension = options.format == ops::ArchiveFormat::Zip ? L".zip" : L".7z";
    auto destination = (parent / ((name.empty() ? Pick(L"压缩包", L"Archive") : name) + extension)).wstring();
    const bool advanced = command == CmdArchiveAdvanced;
    if (advanced && !ShowArchiveCompressDialog(state.hwnd, state.darkMode, Accent(state), destination, options,
        [&](HWND owner, std::wstring& target) {
            const disk::path output(target);
            ui::FilePickerSpec picker;
            picker.mode = ui::PickerMode::Folder;
            picker.title = Pick(L"选择压缩包保存位置", L"Choose archive destination");
            auto folder = pulse::path::ParentDirectory(output).wstring();
            picker.initial_path = folder;
            if (!PickPulsePath(state, owner, std::move(picker), folder)) return false;
            target = (disk::path(folder) / output.filename()).wstring();
            return true;
        })) return;
    const auto result = RunTask<ops::ArchiveWriteResult>(state, Pick(L"压缩文件", L"Compress files"), destination,
        [destination, sources, options, advanced](auto cancel, const auto& progress) {
            return ops::CreateArchive(destination, sources, options, !advanced, cancel, progress);
        });
    if (result.outcome != ops::ArchiveOutcome::Success || state.exit_requested) return;
    const auto folder = pulse::path::ParentDirectory(result.path).wstring();
    state.store.MarkDirty(fs::NormalizePath(folder));
    if (const auto* current = ActiveTab(state);
        current && path::EqualInsensitive(path::StripExtendedPathPrefix(current->current_path), folder))
        RefreshActiveTab(state);
}

void Test(AppState& state, std::wstring file, std::wstring password) {
    const auto title = Pick(L"测试压缩包", L"Test archive");
    for (;;) {
        const auto result = RunTask<ops::ArchiveOperationResult>(state, title, file,
            [file, password](auto cancel, const auto& progress) {
                return ops::TestArchive(file, password, cancel, progress);
            }, false);
        if (state.exit_requested || result.outcome == ops::ArchiveOutcome::Cancelled) return;
        if (result.outcome == ops::ArchiveOutcome::Success) {
            Message(state, title, Pick(L"压缩包完整性测试通过。", L"The archive passed the integrity test."),
                {{file, true, true}});
            return;
        }
        if (result.password_state == ops::ArchivePasswordState::Required) {
            if (!password.empty()) Message(state, title, Get(StringId::ArchivePasswordOrDataError));
            password.clear();
            if (ShowArchivePasswordDialog(state.hwnd, state.darkMode, Accent(state), password) && !password.empty())
                continue;
            return;
        }
        Message(state, title, Pick(L"压缩包完整性测试失败。", L"The archive failed the integrity test."),
            {{result.error, false, false}});
        return;
    }
}

void Checksum(AppState& state, const std::vector<std::wstring>& paths, ops::FileChecksum algorithm) {
    if (paths.empty()) return;
    const std::wstring method = algorithm == ops::FileChecksum::Sha256 ? L"SHA-256" : L"CRC-32";
    const auto result = RunTask<ops::FileChecksumResult>(state, Pick(L"计算校验和", L"Calculate checksums"), method,
        [paths, algorithm](auto cancel, const auto& progress) {
            return ops::CalculateFileChecksums(paths, algorithm, cancel, progress);
        });
    if (state.exit_requested || result.outcome != ops::ArchiveOutcome::Success ||
        result.values.size() != paths.size()) return;
    ui::ConfirmDialogSpec spec;
    spec.title = Pick(L"校验和", L"Checksums");
    spec.message = method;
    spec.confirm_text = Pick(L"复制结果", L"Copy results");
    spec.cancel_text = Get(StringId::Close);
    spec.fit_to_work_area = true;
    bool compare = false;
    if (paths.size() == 1) {
        spec.alternate_text = Pick(L"比对…", L"Compare…");
        spec.alternate_selected = &compare;
    }
    std::wstring clipboard;
    for (size_t index = 0; index < paths.size(); ++index) {
        spec.rows.push_back({paths[index], true, false});
        spec.rows.push_back({result.values[index], false, true});
        if (!clipboard.empty()) clipboard += L"\r\n";
        clipboard += result.values[index];
        if (paths.size() > 1) clipboard += L"  " + paths[index];
    }
    if (!ui::ShowConfirmDialog(state.hwnd, spec, state.darkMode, state.accentColor)) return;
    if (!compare) {
        if (!CopyTextToClipboard(state.hwnd, clipboard))
            Message(state, spec.title, Pick(L"校验和未能复制到剪贴板。", L"Could not copy the checksums to the clipboard."));
        return;
    }
    ui::InputDialogSpec compare_spec;
    compare_spec.title = Pick(L"比对校验和", L"Compare checksum");
    compare_spec.confirm_text = Pick(L"比对", L"Compare");
    compare_spec.width = 520;
    compare_spec.fields.push_back({100, Pick(L"预期的 ", L"Expected ") + method, {}, {}, 100, 256});
    const auto hex = [](const std::wstring& value) {
        const auto first = value.find_first_not_of(L" \t\r\n");
        return first == value.npos ? std::wstring{} : value.substr(first, value.find_last_not_of(L" \t\r\n") - first + 1);
    };
    const auto& actual = result.values.front();
    compare_spec.validate = [&](const auto& values) {
        const auto value = hex(values.front());
        return ui::InputDialogValidation{value.size() == actual.size() &&
            value.find_first_not_of(L"0123456789abcdefABCDEF") == value.npos, {}};
    };
    const auto comparison = ui::ShowInputDialog(state.hwnd, compare_spec, state.darkMode, state.accentColor);
    if (!comparison.accepted) return;
    Message(state, compare_spec.title, path::EqualInsensitive(hex(comparison.values.front()), actual)
        ? Pick(L"校验和一致。", L"The checksums match.") : Pick(L"校验和不一致。", L"The checksums differ."),
        {{actual, false, true}});
}

void Edit(AppState& state, bool remove) {
    const auto* tab = ActiveTab(state);
    if (!tab) return;
    const auto version = EditableArchiveVersion(*tab);
    if (!version) return;
    const auto file = tab->archive_file, prefix = tab->archive_prefix, view = tab->current_path;
    const auto generation = tab->applied_generation;
    const auto still_active = [&] {
        const auto* current = ActiveTab(state);
        return current && current->current_path == view && current->applied_generation == generation &&
            CanEditArchive(*current);
    };
    std::vector<std::wstring> deletions;
    std::vector<ops::ArchiveInput> additions;
    if (remove) {
        ui::ConfirmDialogSpec spec;
        spec.title = Pick(L"从压缩包删除", L"Delete from archive");
        spec.message = Pick(L"永久删除这些包内项目？选中的文件夹及其内容都会删除。",
            L"Permanently delete these archive items? Selected folders and their contents will be removed.");
        spec.confirm_text = Get(StringId::Delete);
        spec.danger = true;
        spec.cancel_is_default = true;
        spec.fit_to_work_area = true;
        for (const auto index : tab->SelectedIndices()) {
            const auto entry = tab->EntryAt(static_cast<size_t>(index));
            deletions.push_back(prefix + entry.name + (entry.is_dir ? L"/" : L""));
            spec.rows.push_back({deletions.back(), true, true});
        }
        if (deletions.empty() || !ui::ShowConfirmDialog(state.hwnd, spec, state.darkMode, state.accentColor)) return;
    } else {
        const auto sources = PickArchiveInputs(state, state.hwnd,
            disk::path(path::StripExtendedPathPrefix(file)).parent_path().wstring());
        if (sources.empty() || !still_active()) return;
        std::optional<ops::ArchiveCollision> all;
        std::vector<ui::ConfirmDialogRow> folders_to_replace;
        for (const auto& source : sources) {
            if (!still_active()) return;
            const auto* current = ActiveTab(state);
            const auto name = disk::path(source).filename().wstring();
            auto existing = std::find_if(current->snapshot->begin(), current->snapshot->end(),
                [&](const auto& entry) { return path::EqualInsensitive(entry.name, name); });
            auto& addition = additions.emplace_back(ops::ArchiveInput{source, {}});
            if (existing == current->snapshot->end()) continue;
            const auto existing_name = existing->name;
            const bool existing_folder = existing->is_dir;
            if (all) {
                addition.collision = all;
            } else {
                ops::ConflictItemInfo conflict;
                conflict.source = source;
                conflict.destination = file + L" / " + prefix + existing_name;
                conflict.destination_is_directory = existing_folder;
                conflict.destination_size = existing->size;
                conflict.destination_modified = existing->mtime;
                conflict.remaining = sources.size() - additions.size();
                const auto answer = ui::ShowFileConflictDialog(state.hwnd, conflict, state.darkMode, state.accentColor);
                if (answer.choice == ops::ConflictChoice::Cancel) return;
                addition.collision = answer.choice == ops::ConflictChoice::Replace ? ops::ArchiveCollision::Replace :
                    answer.choice == ops::ConflictChoice::KeepBoth ? ops::ArchiveCollision::KeepBoth : ops::ArchiveCollision::Skip;
                if (answer.apply_to_all) all = addition.collision;
            }
            if (existing_folder && addition.collision == ops::ArchiveCollision::Replace)
                folders_to_replace.push_back({prefix + existing_name, true, true});
        }
        if (!folders_to_replace.empty()) {
            ui::ConfirmDialogSpec spec;
            spec.title = Pick(L"替换包内文件夹", L"Replace archive folders");
            spec.message = Pick(L"同名文件夹及其全部内容将被替换。", L"The existing folders and all their contents will be replaced.");
            spec.confirm_text = Pick(L"替换文件夹", L"Replace folders");
            spec.danger = true;
            spec.cancel_is_default = true;
            spec.fit_to_work_area = true;
            spec.rows = std::move(folders_to_replace);
            if (!ui::ShowConfirmDialog(state.hwnd, spec, state.darkMode, state.accentColor)) return;
        }
    }
    if (!still_active()) return;
    const auto result = RunTask<ops::ArchiveWriteResult>(state,
        remove ? Pick(L"从压缩包删除", L"Delete from archive") : Pick(L"添加到压缩包", L"Add to archive"),
        file, [file, prefix, additions, deletions, version](auto cancel, const auto& progress) {
            return ops::EditArchive(file, prefix, additions, deletions, cancel, progress, version);
        });
    if (state.core.exiting || result.outcome != ops::ArchiveOutcome::Success) return;
    RefreshEditedArchiveViews(state, result.path);
}
} // namespace

ui::FluentMenuItem ArchiveMenuItem(int command, bool enabled) {
    ui::FluentMenuItem item;
    item.command = command;
    item.enabled = enabled;
    switch (command) {
    case CmdArchiveAdd: item.text = Pick(L"添加…", L"Add…"); item.glyph = L"\xE710"; break;
    case CmdArchiveDelete: item.text = Pick(L"删除…", L"Delete…"); item.glyph = L"\xE74D"; break;
    case CmdArchiveOpen: item.text = Pick(L"打开压缩包", L"Open archive"); break;
    case CmdArchiveExtract: item.text = Pick(L"解压到…", L"Extract to…"); break;
    case CmdArchiveExtractHere: item.text = Pick(L"解压到此处", L"Extract here"); break;
    case CmdArchiveExtractFolder: item.text = Pick(L"解压到同名文件夹", L"Extract to same-named folder"); break;
    case CmdArchiveTest: item.text = Pick(L"测试压缩包", L"Test archive"); break;
    case CmdArchiveCreateZip: item.text = Pick(L"压缩为 ZIP", L"Compress to ZIP"); break;
    case CmdArchiveCreate7z: item.text = Pick(L"压缩为 7z", L"Compress to 7z"); break;
    case CmdArchiveAdvanced: item.text = Pick(L"高级压缩…", L"Advanced compression…"); break;
    case CmdArchiveSha256: item.text = L"SHA-256"; break;
    case CmdArchiveCrc32: item.text = L"CRC-32"; break;
    case CmdExtract: item.text = Get(StringId::ArchiveExtract) + L"…"; break;
    case CmdExtractAll: item.text = Get(StringId::ArchiveExtractAll) + L"…"; break;
    }
    return item;
}

std::vector<ui::FluentMenuItem> ArchiveViewMenu(const app::Tab& tab, bool background) {
    std::vector<ui::FluentMenuItem> items;
    const bool selected = !background && tab.SelectedCount() > 0;
    if (selected) {
        auto open = ArchiveMenuItem(CmdArchiveOpen, tab.SelectedCount() == 1);
        open.text = Get(StringId::Open);
        items.push_back(std::move(open));
        items.push_back(ArchiveMenuItem(CmdExtract));
    }
    items.push_back(ArchiveMenuItem(CmdExtractAll, !tab.loading));
    items.push_back(ArchiveMenuItem(CmdArchiveAdd, CanEditArchive(tab)));
    if (selected) items.push_back(ArchiveMenuItem(CmdArchiveDelete, CanEditArchive(tab)));
    items.push_back(ArchiveMenuItem(CmdArchiveTest, !tab.loading));
    return items;
}

void AppendArchiveFileCommands(std::vector<ui::FluentMenuItem>& items, const app::Tab& tab,
    const std::vector<std::wstring>& paths) {
    if (paths.empty() || std::ranges::any_of(paths, path::IsDriveRootPath)) return;
    const auto indices = tab.SelectedIndices();
    if (indices.size() != paths.size()) return;
    const bool files_only = std::ranges::all_of(indices, [&](const int index) {
        return !tab.EntryAt(static_cast<size_t>(index)).is_dir;
    });
    if (files_only && paths.size() == 1 && ops::IsArchivePath(paths.front())) {
        ui::FluentMenuItem archive;
        archive.text = Pick(L"压缩包", L"Archive");
        archive.glyph = L"\xE7B8";
        archive.children = {ArchiveMenuItem(CmdArchiveOpen), ArchiveMenuItem(CmdArchiveExtract),
            ArchiveMenuItem(CmdArchiveExtractHere), ArchiveMenuItem(CmdArchiveExtractFolder), ArchiveMenuItem(CmdArchiveTest)};
        items.push_back(std::move(archive));
    }
    ui::FluentMenuItem compress;
    compress.text = Pick(L"压缩", L"Compress");
    compress.glyph = L"\xF012";
    compress.children = {ArchiveMenuItem(CmdArchiveCreateZip), ArchiveMenuItem(CmdArchiveCreate7z),
        ArchiveMenuItem(CmdArchiveAdvanced)};
    items.push_back(std::move(compress));
    if (files_only) {
        ui::FluentMenuItem checksum;
        checksum.text = Pick(L"校验和", L"Checksums");
        checksum.glyph = L"\xE928";
        checksum.children = {ArchiveMenuItem(CmdArchiveSha256), ArchiveMenuItem(CmdArchiveCrc32)};
        items.push_back(std::move(checksum));
    }
}

void RunArchiveCommand(AppState& state, int command) {
    const auto* tab = ActiveTab(state);
    if (!tab) return;
    if (IsArchiveView(tab->current_path)) {
        switch (command) {
        case CmdArchiveAdd: Edit(state, false); break;
        case CmdArchiveDelete: Edit(state, true); break;
        case CmdArchiveTest: if (!tab->loading) Test(state, tab->archive_file, tab->archive_password); break;
        case CmdArchiveOpen: OpenArchiveSelection(state); break;
        }
        return;
    }
    const auto paths = SelectedFullPaths(*tab);
    if (paths.empty()) return;
    switch (command) {
    case CmdArchiveCreateZip:
    case CmdArchiveCreate7z:
    case CmdArchiveAdvanced: Compress(state, command, paths); return;
    case CmdArchiveSha256: Checksum(state, paths, ops::FileChecksum::Sha256); return;
    case CmdArchiveCrc32: Checksum(state, paths, ops::FileChecksum::Crc32); return;
    }
    if (paths.size() != 1 || !ops::IsArchivePath(paths.front())) return;
    switch (command) {
    case CmdArchiveOpen: NavigateTo(state, ArchiveViewPath(paths.front())); break;
    case CmdArchiveExtract: ExtractArchiveFile(state, paths.front(), ArchiveExtractMode::Dialog); break;
    case CmdArchiveExtractHere: ExtractArchiveFile(state, paths.front(), ArchiveExtractMode::Here); break;
    case CmdArchiveExtractFolder: ExtractArchiveFile(state, paths.front(), ArchiveExtractMode::OwnFolder); break;
    case CmdArchiveTest: Test(state, paths.front(), {}); break;
    }
}

void RunArchiveShellAction(AppState& state, std::wstring_view action, const std::wstring& path) {
    if (!ops::IsArchivePath(path)) return;
    if (action == L"extract") ExtractArchiveFile(state, path, ArchiveExtractMode::Dialog);
    else if (action == L"extract-here") ExtractArchiveFile(state, path, ArchiveExtractMode::Here);
    else if (action == L"extract-folder") ExtractArchiveFile(state, path, ArchiveExtractMode::OwnFolder);
    else if (action == L"test") Test(state, path, {});
}
} // namespace pulse
