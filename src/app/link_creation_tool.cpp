// SPDX-License-Identifier: Apache-2.0
#include "link_creation_tool.h"

#include "app_file_picker.h"
#include "app_commands.h"
#include "app_hosted_edit.h"
#include "app_runtime.h"
#include "settings_input.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "../ops/create_link.h"
#include "../ui/dialog_keyboard.h"
#include "../ui/edit_host.h"
#include "../ui/edit_composition.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <optional>

namespace pulse {
struct LinkCreationForm {
    std::array<std::wstring, 2> paths;
    std::array<HWND, 2> edits{};
    std::shared_ptr<WindowResultMailbox<DWORD>> mailbox;
    std::optional<DWORD> result;
    int type = 0;
    bool destination_valid = false;
    bool pending = false;
};

namespace {
using I = l10n::StringId;
using ops::LinkType;
using H = ui::HitTestResult;
namespace fsys = std::filesystem;
constexpr int kFirstLinkPathEditId = 0x1800;

LinkCreationForm& EditForm(AppState& state) {
    if (!state.link_creation) state.link_creation = std::make_shared<LinkCreationForm>();
    return *state.link_creation;
}

const LinkCreationForm& ReadForm(const AppState& state) {
    static const LinkCreationForm empty;
    return state.link_creation ? *state.link_creation : empty;
}

bool HasPath(const std::wstring& path) {
    return path.find_first_not_of(L" \t\"") != std::wstring::npos;
}

bool CanCreate(const LinkCreationForm& form) {
    return !form.pending && form.destination_valid && HasPath(form.paths[0]);
}

bool LinkPageVisible(AppState& state) {
    const auto* tab = ActiveTab(state);
    return tab && tab->current_path == L"pulse:settings:create-link";
}

std::wstring ResultText(DWORD error) {
    if (!error) return l10n::Pick(L"链接已创建。", L"Link created.");
    if (error == ERROR_PRIVILEGE_NOT_HELD)
        return l10n::Pick(L"创建符号链接需要 Windows 开发人员模式或管理员权限。",
            L"Creating symbolic links requires Windows Developer Mode or administrator privileges.");
    return format::FileOperationErrorText(HRESULT_FROM_WIN32(error));
}

D2D1_RECT_F WindowBounds(const AppState& state) {
    return D2D1::RectF(0, 0, static_cast<float>(state.compositor.Width()), static_cast<float>(state.compositor.Height()));
}

void SetPath(AppState& state, int index, std::wstring value) {
    auto& form = EditForm(state);
    if (form.paths[index] == value) return;
    form.paths[index] = std::move(value);
    if (index == 1) form.destination_valid = ops::IsLinkDestinationPath(form.paths[1]);
    form.result.reset();
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void Submit(AppState& state) {
    if (!LinkPageVisible(state) || !state.link_creation || !CanCreate(*state.link_creation)) return;
    auto& form = *state.link_creation;
    if (!form.mailbox)
        form.mailbox = std::make_shared<WindowResultMailbox<DWORD>>(state.hwnd, WM_LINK_CREATION_RESULT);
    form.result.reset();
    form.pending = state.worker.EnqueueIo([type = static_cast<LinkType>(form.type),
        target = form.paths[0], link = form.paths[1], mailbox = form.mailbox]() mutable {
        DWORD error = ERROR_NOT_ENOUGH_MEMORY;
        try { error = ops::CreateFileSystemLink(type, std::move(link), std::move(target)); }
        catch (const std::bad_alloc&) {}
        mailbox->Publish(error);
    });
    if (!form.pending) form.result = ERROR_NOT_READY;
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

LRESULT CALLBACK LinkPathEditProc(HWND edit, UINT msg, WPARAM key, LPARAM param, UINT_PTR, DWORD_PTR ref) {
    auto& state = *reinterpret_cast<AppState*>(ref);
    ui::TrackDialogEditComposition(edit, msg);
    if (msg == WM_NCHITTEST && (GetFocus() != edit || ui::EditSurfaceOpacity(edit) == 0)) return HTTRANSPARENT;
    if (msg == WM_KILLFOCUS) {
        state.compositor.SetEditOpacity(edit, 0.0f);
        InvalidateRect(state.hwnd, nullptr, FALSE);
    }
    if (!ui::DialogEditComposing(edit)) {
        if (msg == WM_KEYDOWN) {
            if ((key == VK_TAB || key == VK_PRIOR || key == VK_NEXT) &&
                HandleSettingsKey(state, key, param)) return 0;
            if (key == VK_RETURN) { Submit(state); return 0; }
            if (key == VK_ESCAPE) { SetFocus(state.hwnd); return 0; }
        }
        if (msg == WM_CHAR && (key == VK_TAB || key == VK_RETURN || key == VK_ESCAPE)) return 0;
        if (HandleHostedEditShortcut(state, msg, key, param)) return 0;
    }
    if (msg == WM_MOUSEWHEEL) return SendMessageW(state.hwnd, msg, key, param);
    const auto text = ui::ChildEditColor(ui::ChildEditTextColor(state.darkMode));
    const auto background = ui::ChildEditColor(ui::ChildEditBackColor(state.darkMode));
    auto* format = state.compositor.TextFormat();
    LRESULT result = 0;
    if (ui::HandleChildEditMessage(state.compositor, format, text, background,
            ui::ChildEditBackBrush(state.editBrush), edit, msg, key, param, result)) return result;
    return ui::DefPresentedChildEditProc(state.compositor, format, text, background, edit, msg, key, param);
}

void PlaceEditor(AppState& state, HWND edit, D2D1_RECT_F field, const D2D1_RECT_F& content, bool settled) {
    const bool visible = settled && field.top >= content.top && field.bottom <= content.bottom &&
        field.left >= content.left && field.right <= content.right;
    // During the page transition, the composited settings surface carries the draft text.
    const BYTE opacity = visible ? 255 : 0;
    if (ui::EditSurfaceOpacity(edit) != opacity) state.compositor.SetEditOpacity(edit, visible ? 1.0f : 0.0f);
    field.left += 3 * state.scale;
    field.right -= 3 * state.scale;
    PlaceHostedEdit(edit, state.hwnd, field, state.scale, 7, 7);
}

H PathControl(AppState& state, int index, const ui::WindowViewModel& vm) {
    for (const auto& control : state.renderer.SettingsControls(vm, WindowBounds(state)))
        if (control.region == H::SettingsCreateLink && control.index == ui::LinkTargetPath + index) return control;
    return {};
}

void ChooseType(AppState& state, D2D1_RECT_F bounds) {
    if (!EnsureMenu(state)) return;
    const auto options = ui::LinkCreationTypes();
    std::vector<ui::FluentMenuItem> items;
    for (size_t i = 0; i < options.size(); ++i) {
        auto& item = items.emplace_back();
        item.command = static_cast<int>(i) + 1;
        item.text = options[i];
        item.checked = static_cast<int>(i) == ReadForm(state).type;
    }
    RECT anchor{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top),
        static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
    MapWindowPoints(state.hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
    state.menu->SetTheme(state.darkMode, state.accentColor);
    const int selected = state.menu->TrackDropdown(anchor, std::move(items)) - 1;
    if (selected >= 0 && selected != ReadForm(state).type) {
        auto& form = EditForm(state);
        form.type = selected;
        form.result.reset();
    }
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void Browse(AppState& state, int index) {
    const auto type = static_cast<LinkType>(ReadForm(state).type);
    ui::FilePickerSpec picker;
    picker.mode = index == 1 || type == LinkType::DirectorySymbolic || type == LinkType::Junction
        ? ui::PickerMode::Folder : ui::PickerMode::Open;
    picker.title = index == 0 ? l10n::Pick(L"选择目标", L"Choose target")
        : l10n::Pick(L"选择新链接所在文件夹", L"Choose the folder for the new link");
    std::wstring value;
    if (!PickPulsePath(state, state.hwnd, std::move(picker), value, {}, false)) return;
    if (index == 1) {
        const auto filename = fsys::path(ReadForm(state).paths[index]).filename().native();
        value = (fsys::path(value) / (path::IsValidFileName(filename) ? filename : std::wstring{})).native();
    }
    SetPath(state, index, std::move(value));
    const auto hit = PathControl(state, index, BuildVm(state, false));
    if (hit.region == H::SettingsCreateLink) {
        state.settings_input.focus = hit;
        const auto& form = ReadForm(state);
        if (const HWND edit = form.edits[index])
            SetWindowTextW(edit, form.paths[index].c_str());
        FocusLinkCreationPath(state, hit);
    }
}
}

void PopulateLinkCreationView(AppState& state, ui::WindowViewModel& vm) {
    const auto& form = ReadForm(state);
    auto& view = vm.settings_link_creation;
    view.type = form.type;
    view.paths = form.paths;
    view.ready = CanCreate(form);
    const HWND focus = GetFocus();
    for (int i = 0; i < 2; ++i) if (focus && focus == form.edits[i]) view.focused_path = i;
    if (form.pending) view.status = l10n::Pick(L"正在创建链接…", L"Creating link…");
    else if (form.result) {
        view.status = ResultText(*form.result);
        view.error = *form.result != ERROR_SUCCESS;
    } else if (HasPath(form.paths[0]) && HasPath(form.paths[1]) && !form.destination_valid) {
        view.status = l10n::Pick(L"请输入带名称的完整链接路径。", L"Enter a full path including the new link’s name.");
        view.error = true;
    }
}

void ActivateLinkCreationControl(AppState& state, const H& hit) {
    switch (hit.index) {
    case ui::LinkTypeChoice: ChooseType(state, hit.control_bounds); break;
    case ui::LinkTargetPath:
    case ui::LinkDestinationPath: FocusLinkCreationPath(state, hit); break;
    case ui::LinkBrowseTarget:
    case ui::LinkBrowseDestination: Browse(state, hit.index - ui::LinkBrowseTarget); break;
    case ui::LinkCreate: Submit(state); break;
    }
}

void FocusLinkCreationPath(AppState& state, const H& hit) {
    if (hit.region != H::SettingsCreateLink || (hit.index != ui::LinkTargetPath && hit.index != ui::LinkDestinationPath)) return;
    const int index = hit.index - ui::LinkTargetPath;
    auto& form = EditForm(state);
    HWND& edit = form.edits[index];
    if (!edit) {
        edit = CreateHostedEdit(state, LinkPathEditProc);
        if (!edit) return;
        SetWindowLongPtrW(edit, GWLP_ID, kFirstLinkPathEditId + index);
        SendMessageW(edit, EM_SETLIMITTEXT, 32767, 0);
        SetWindowTextW(edit, form.paths[index].c_str());
    }
    const auto vm = BuildVm(state, false);
    const auto content = state.renderer.SettingsContentBounds(vm, WindowBounds(state));
    PlaceEditor(state, edit, hit.control_bounds, content, !state.renderer.SettingsContentTransitionPending());
    ShowWindow(edit, SW_SHOWNA);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, static_cast<WPARAM>(-1), -1);
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void LayoutLinkCreationEditor(AppState& state) {
    if (!state.link_creation) return;
    const auto& form = *state.link_creation;
    const auto& vm = state.hitTestVm;
    const bool active = vm.settings_open && vm.settings_page == 12;
    const HWND focus = GetFocus();
    for (int path = 0; path < 2; ++path) {
        const HWND edit = form.edits[path];
        if (!edit) continue;
        if (!active || edit != focus) {
            if (!active && edit == focus) SetFocus(state.hwnd);
            if (IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
            continue;
        }
        const auto target = PathControl(state, path, vm);
        const auto content = state.renderer.SettingsContentBounds(vm, WindowBounds(state));
        PlaceEditor(state, edit, target.control_bounds, content,
            target.region == H::SettingsCreateLink && !state.renderer.SettingsContentTransitionPending());
    }
}

bool SyncLinkCreationEdit(AppState& state, HWND edit) {
    if (!state.link_creation) return false;
    const auto& edits = state.link_creation->edits;
    const auto found = std::find(edits.begin(), edits.end(), edit);
    if (found == edits.end()) return false;
    const int length = GetWindowTextLengthW(edit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(GetWindowTextW(edit, value.data(), length + 1));
    SetPath(state, static_cast<int>(found - edits.begin()), std::move(value));
    return true;
}

void ApplyLinkCreationResults(AppState& state, WPARAM identity) {
    if (!state.link_creation || !state.link_creation->mailbox) return;
    auto& form = *state.link_creation;
    for (const DWORD error : form.mailbox->Take(identity)) {
        form.pending = false;
        form.result = error;
        if (!LinkPageVisible(state)) {
            const auto title = l10n::Get(I::SettingsCreateLink);
            if (error) state.notification_toast.ShowError(state.hwnd, title, ResultText(error));
            else state.notification_toast.Show(state.hwnd, title, ResultText(error), false);
        }
    }
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void UpdateLinkCreationEditorFont(const AppState& state) {
    if (!state.link_creation) return;
    for (HWND edit : state.link_creation->edits)
        if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(state.editFont), TRUE);
}

void CloseLinkCreation(const AppState& state) {
    if (state.link_creation && state.link_creation->mailbox) state.link_creation->mailbox->Close();
}
}
