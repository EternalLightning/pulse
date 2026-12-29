// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/path_parent.h"
#include "archive_dialog.h"
#include "../ui/input_dialog.h"
#include "../ui/edit_host.h"
#include "../common/localization.h"
#include "../common/file_name.h"
#include <filesystem>

namespace pulse::app {
std::wstring SuggestedArchiveFolder(const std::wstring& archive_path) {
    const std::filesystem::path archive(archive_path);
    auto name = archive.stem();
    if (archive.extension() == L".001" &&
        (path::EqualInsensitive(name.extension().wstring(), L".zip") ||
         path::EqualInsensitive(name.extension().wstring(), L".7z"))) name = name.stem();
    return name.wstring();
}

bool ShowArchiveExtractDialog(HWND owner, bool dark, COLORREF accent,
                              const std::wstring& archive_path, bool all,
                              ArchiveExtractOptions& options,
                              const std::function<bool(HWND, std::wstring&)>& pick_folder) {
    const std::filesystem::path archive(archive_path);
    const auto destination = options.destination.empty()
        ? path::StripExtendedPathPrefix(pulse::path::ParentDirectory(archive).wstring()) : options.destination;
    ui::InputDialogSpec spec;
    spec.window_class = L"PulseArchiveDialog";
    spec.title = l10n::Get(l10n::StringId::ArchiveExtractTitle);
    spec.glyph = L"\xE896";
    spec.confirm_text = l10n::Get(l10n::StringId::ArchiveExtract);
    spec.width = 520;
    spec.height = all ? 408.0f : 348.0f;
    spec.close_id = 104;
    spec.fields.push_back({100, l10n::Get(l10n::StringId::ArchiveDestination), destination, {}, 100, 32767});
    spec.fields.push_back({101, l10n::Get(l10n::StringId::ArchiveOptionalPassword), options.password, {}, 192, 4096, true});
    spec.browse_text = l10n::Get(l10n::StringId::DupBrowse);
    spec.browse = [pick_folder](HWND dialog, std::wstring& value) {
        return pick_folder && pick_folder(dialog, value);
    };
    if (all) {
        spec.fields.push_back({106, l10n::Get(l10n::StringId::ArchiveCreateFolderPrefix),
            options.folder_name.empty() ? SuggestedArchiveFolder(archive_path) : options.folder_name, {}, 240});
        spec.last_field_checked = options.create_folder;
    }
    spec.checkbox_text = l10n::Get(l10n::StringId::ArchiveOpenAfterExtract);
    spec.checked = options.open_after_extract;
    spec.validate = [](const std::vector<std::wstring>& values) {
        if (values.size() == 3 && !path::IsValidFileName(values[2]))
            return ui::InputDialogValidation{false, l10n::Get(l10n::StringId::InvalidName)};
        return ui::InputDialogValidation{!values.front().empty(), {}};
    };
    auto input = ui::ShowInputDialog(owner, spec, dark, ui::ChildEditColor(accent));
    if (!input.accepted) return false;
    options.destination = std::move(input.values[0]);
    options.password = std::move(input.values[1]);
    options.create_folder = input.values.size() == 3;
    options.folder_name = options.create_folder ? std::move(input.values[2]) : std::wstring{};
    options.open_after_extract = input.checked;
    return true;
}

bool ShowArchivePasswordDialog(HWND owner, bool dark, COLORREF accent, std::wstring& password) {
    ui::InputDialogSpec spec;
    spec.window_class = L"PulseArchiveDialog";
    spec.title = l10n::Get(l10n::StringId::ArchivePassword);
    spec.glyph = L"\xE72E";
    spec.width = 420;
    spec.close_id = 104;
    spec.fields.push_back({101, l10n::Get(l10n::StringId::ArchiveEnterPassword), password, {}, 100, 4096, true});
    auto input = ui::ShowInputDialog(owner, spec, dark, ui::ChildEditColor(accent));
    if (input.accepted) password = std::move(input.values.front());
    return input.accepted;
}
} // namespace pulse::app
