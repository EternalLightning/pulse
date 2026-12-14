// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "new_item_dialog.h"
#include "paste_file_name.h"
#include "../ui/input_dialog.h"
#include "../ui/edit_host.h"
#include "../common/localization.h"

namespace pulse::app {
std::wstring PromptPasteFileName(HWND owner, ops::ClipboardContentKind kind, bool dark, COLORREF accent,
                                 std::wstring* entered) {
    using I = l10n::StringId;
    ui::InputDialogSpec spec;
    spec.window_class = L"PulseNewItemDialog";
    spec.title = l10n::Get(I::PasteAsFile);
    spec.glyph = L"\xE77F";
    spec.confirm_text = l10n::Get(I::PickerSave);
    const auto label = kind == ops::ClipboardContentKind::Image ? I::PasteImageName : I::PasteTextName;
    const auto initial = entered ? *entered : std::wstring{};
    spec.select_all = !initial.empty();
    spec.select_stem = PasteFileName(initial, kind) == initial;
    spec.fields.push_back({100, l10n::Get(label), initial, l10n::Get(I::PickerFileName)});
    spec.validate = [kind, taken = PasteFileName(initial, kind)](const std::vector<std::wstring>& values) {
        const auto name = PasteFileName(values.front(), kind);
        if (!taken.empty() && name == taken)
            return ui::InputDialogValidation{false, l10n::Get(I::RenameTargetExists)};
        const bool valid = !name.empty();
        return ui::InputDialogValidation{valid, !valid && !values.front().empty()
            ? l10n::Get(I::InvalidName) : std::wstring{}};
    };
    const auto input = ui::ShowInputDialog(owner, spec, dark, ui::ChildEditColor(accent));
    if (!input.accepted) return {};
    if (entered) *entered = input.values.front();
    return PasteFileName(input.values.front(), kind);
}

bool PromptNewItemName(HWND owner, const std::wstring& title, bool dark,
                       COLORREF accent, std::wstring& result, size_t max_length,
                       std::wstring initial, bool directory) {
    ui::InputDialogSpec spec;
    spec.window_class = L"PulseNewItemDialog";
    spec.title = title;
    spec.glyph = L"\xE710";
    spec.confirm_text = l10n::Get(l10n::StringId::CreateItemAction);
    spec.select_stem = !directory;
    const bool conflict = !initial.empty();
    auto name = ui::PromptFileName(owner, std::move(spec), std::move(initial), max_length, dark,
                                   ui::ChildEditColor(accent), conflict);
    if (name.empty()) return false;
    result = std::move(name);
    return true;
}

std::wstring PromptRenameRetry(HWND owner, std::wstring initial, bool directory, bool dark,
                               COLORREF accent, std::function<bool()> still_valid) {
    ui::InputDialogSpec spec;
    spec.window_class = L"PulseNewItemDialog";
    spec.title = spec.confirm_text = l10n::Get(l10n::StringId::Rename);
    spec.glyph = L"\xE8AC";
    spec.select_stem = !directory;
    spec.still_valid = std::move(still_valid);
    return ui::PromptFileName(owner, std::move(spec), std::move(initial), 255, dark,
                              ui::ChildEditColor(accent), true);
}
} // namespace pulse::app
