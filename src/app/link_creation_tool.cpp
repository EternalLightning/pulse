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

#include <array>
#include <filesystem>
#include <optional>

namespace pulse {
struct LinkResult {
    HRESULT error;
    std::wstring message;
};

struct LinkCardForm {
    std::array<std::wstring, 2> paths;
    std::array<HWND, 2> edits{};
    std::shared_ptr<WindowResultMailbox<LinkResult>> mailbox;
    std::optional<LinkResult> result;
    int type = 0;
    bool source_valid = false;
    bool destination_valid = false;
    bool pending = false;
};

struct LinkCreationForm {
    std::array<LinkCardForm, ui::LinkCardCount> cards;
    uint64_t migration_task = 0;
};

namespace {
using ops::LinkType;
using H = ui::HitTestResult;
namespace fsys = std::filesystem;
constexpr int kFirstLinkPathEditId = 0x1800;

LinkCardForm& EditForm(AppState& state, int card) {
    if (!state.link_creation) state.link_creation = std::make_shared<LinkCreationForm>();
    return state.link_creation->cards[card];
}

const LinkCardForm& ReadForm(const AppState& state, int card) {
    static const LinkCardForm empty;
    return state.link_creation ? state.link_creation->cards[card] : empty;
}

bool HasPath(const std::wstring& path) {
    return path.find_first_not_of(L" \t\"") != std::wstring::npos;
}

bool CanCreate(const LinkCardForm& form, int card) {
    return !form.pending && form.destination_valid && form.source_valid &&
        !(card == ui::LinkMigrationCard && form.result && SUCCEEDED(form.result->error));
}

void ValidatePaths(LinkCardForm& form, int card) {
    const bool migrate = card == ui::LinkMigrationCard;
    form.source_valid = migrate ? !ops::LinkMigrationPath(form.paths[0], true).empty() : HasPath(form.paths[0]);
    form.destination_valid = migrate ? !ops::LinkMigrationPath(form.paths[1], false).empty() :
        ops::IsLinkDestinationPath(form.paths[1]);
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

void SetPath(AppState& state, int card, int index, std::wstring value) {
    auto& form = EditForm(state, card);
    if (form.pending || form.paths[index] == value) return;
    form.paths[index] = std::move(value);
    ValidatePaths(form, card);
    form.result.reset();
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void Submit(AppState& state, int card) {
    if (!LinkPageVisible(state) || !state.link_creation || card < 0 || card >= ui::LinkCardCount) return;
    auto& form = state.link_creation->cards[card];
    if (!CanCreate(form, card)) return;
    if (!form.mailbox)
        form.mailbox = std::make_shared<WindowResultMailbox<LinkResult>>(state.hwnd, WM_LINK_CREATION_RESULT);
    SetFocus(state.hwnd);
    form.result.reset();
    if (card == ui::LinkMigrationCard) {
        ops::OpRequest request;
        request.type = ops::OpType::Move;
        request.sources = {ops::LinkMigrationPath(form.paths[0], true)};
        request.dest_dir = ops::LinkMigrationPath(form.paths[1], false);
        request.link_migration_completed = [mailbox = form.mailbox](HRESULT error, std::wstring message) {
            mailbox->Publish({error, std::move(message)});
        };
        state.link_creation->migration_task = state.ops.Submit(std::move(request));
        form.pending = state.link_creation->migration_task != 0;
    } else {
        form.pending = state.worker.EnqueueIo([type = static_cast<LinkType>(form.type),
            target = form.paths[0], link = form.paths[1], mailbox = form.mailbox]() mutable {
            DWORD error = ERROR_NOT_ENOUGH_MEMORY;
            try { error = ops::CreateFileSystemLink(type, std::move(link), std::move(target)); }
            catch (const std::bad_alloc&) {}
            mailbox->Publish({HRESULT_FROM_WIN32(error), ResultText(error)});
        });
    }
    if (!form.pending) form.result = LinkResult{HRESULT_FROM_WIN32(ERROR_NOT_READY), ResultText(ERROR_NOT_READY)};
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
            if (key == VK_RETURN) {
                Submit(state, (GetDlgCtrlID(edit) - kFirstLinkPathEditId) / 2);
                return 0;
            }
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

H PathControl(AppState& state, int card, int index, const ui::WindowViewModel& vm) {
    for (const auto& control : state.renderer.SettingsControls(vm, WindowBounds(state)))
        if (control.region == H::SettingsCreateLink && control.sub_index == card &&
            control.index == ui::LinkTargetPath + index) return control;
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
        item.checked = static_cast<int>(i) == ReadForm(state, ui::LinkManualCard).type;
    }
    RECT anchor{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top),
        static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
    MapWindowPoints(state.hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
    state.menu->SetTheme(state.darkMode, state.accentColor);
    const int selected = state.menu->TrackDropdown(anchor, std::move(items)) - 1;
    if (selected >= 0 && selected != ReadForm(state, ui::LinkManualCard).type) {
        auto& form = EditForm(state, ui::LinkManualCard);
        form.type = selected;
        form.result.reset();
    }
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void Browse(AppState& state, int card, int index, bool source_folder = false) {
    const auto& draft = ReadForm(state, card);
    const bool migrate = card == ui::LinkMigrationCard;
    const auto type = static_cast<LinkType>(draft.type);
    ui::FilePickerSpec picker;
    picker.mode = index == 1 || source_folder || (!migrate && (type == LinkType::DirectorySymbolic || type == LinkType::Junction))
        ? ui::PickerMode::Folder : ui::PickerMode::Open;
    if (migrate) picker.title = index == 1 ? l10n::Pick(L"选择目标文件夹", L"Choose destination folder") :
        source_folder ? l10n::Pick(L"选择源文件夹", L"Choose source folder") : l10n::Pick(L"选择源文件", L"Choose source file");
    else picker.title = index == 0 ? l10n::Pick(L"选择目标", L"Choose target")
        : l10n::Pick(L"选择新链接所在文件夹", L"Choose the folder for the new link");
    std::wstring value;
    if (!PickPulsePath(state, state.hwnd, std::move(picker), value, {}, false)) return;
    if (index == 1 && !migrate) {
        const auto filename = fsys::path(draft.paths[index]).filename().native();
        value = (fsys::path(value) / (path::IsValidFileName(filename) ? filename : std::wstring{})).native();
    }
    SetPath(state, card, index, std::move(value));
    const auto hit = PathControl(state, card, index, BuildVm(state, false));
    if (hit.region == H::SettingsCreateLink) {
        state.settings_input.focus = hit;
        if (const HWND edit = draft.edits[index])
            SetWindowTextW(edit, draft.paths[index].c_str());
        FocusLinkCreationPath(state, hit);
    }
}
}

bool IsLinkMigrationTask(const AppState& state, uint64_t task_id) {
    return task_id && state.link_creation && state.link_creation->migration_task == task_id;
}

void PopulateLinkCreationView(AppState& state, ui::WindowViewModel& vm) {
    const HWND focus = GetFocus();
    for (int card = 0; card < ui::LinkCardCount; ++card) {
        const bool migrate = card == ui::LinkMigrationCard;
        const auto& form = ReadForm(state, card);
        auto& view = vm.settings_link_creation[card];
        view.type = form.type;
        view.pending = form.pending;
        view.paths = form.paths;
        view.ready = CanCreate(form, card);
        for (int i = 0; i < 2; ++i) if (focus && focus == form.edits[i]) view.focused_path = i;
        if (form.pending) view.status = migrate ? l10n::Pick(L"正在迁移…", L"Moving and linking…") :
            l10n::Pick(L"正在创建链接…", L"Creating link…");
        else if (form.result) {
            view.status = form.result->message;
            view.error = FAILED(form.result->error);
        } else if (migrate && HasPath(form.paths[0]) && !form.source_valid) {
            view.status = l10n::Pick(L"请输入源文件或文件夹的完整路径。", L"Enter the full path of a file or folder.");
            view.error = true;
        } else if (HasPath(form.paths[0]) && HasPath(form.paths[1]) && !form.destination_valid) {
            view.status = migrate ? l10n::Pick(L"请输入目标文件夹的完整路径。", L"Enter the full destination folder path.") :
                l10n::Pick(L"请输入带名称的完整链接路径。", L"Enter a full path including the new link’s name.");
            view.error = true;
        }
    }
}

void ActivateLinkCreationControl(AppState& state, const H& hit) {
    const int card = hit.sub_index;
    if (card < 0 || card >= ui::LinkCardCount || ReadForm(state, card).pending) return;
    switch (hit.index) {
    case ui::LinkBrowseSourceFolder: Browse(state, card, 0, true); break;
    case ui::LinkTypeChoice: ChooseType(state, hit.control_bounds); break;
    case ui::LinkTargetPath:
    case ui::LinkDestinationPath: FocusLinkCreationPath(state, hit); break;
    case ui::LinkBrowseTarget:
    case ui::LinkBrowseDestination: Browse(state, card, hit.index - ui::LinkBrowseTarget); break;
    case ui::LinkCreate: Submit(state, card); break;
    }
}

void FocusLinkCreationPath(AppState& state, const H& hit) {
    if (hit.region != H::SettingsCreateLink || (hit.index != ui::LinkTargetPath && hit.index != ui::LinkDestinationPath)) return;
    const int card = hit.sub_index;
    if (card < 0 || card >= ui::LinkCardCount || ReadForm(state, card).pending) return;
    const int index = hit.index - ui::LinkTargetPath;
    auto& form = EditForm(state, card);
    HWND& edit = form.edits[index];
    if (!edit) {
        edit = CreateHostedEdit(state, LinkPathEditProc);
        if (!edit) return;
        SetWindowLongPtrW(edit, GWLP_ID, kFirstLinkPathEditId + 2 * card + index);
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
    const auto& vm = state.hitTestVm;
    const bool active = vm.settings_open && vm.settings_page == 12;
    const HWND focus = GetFocus();
    for (int card = 0; card < ui::LinkCardCount; ++card) {
        const auto& form = state.link_creation->cards[card];
        for (int path = 0; path < 2; ++path) {
            const HWND edit = form.edits[path];
            if (!edit) continue;
            if (!active || edit != focus) {
                if (!active && edit == focus) SetFocus(state.hwnd);
                if (IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
                continue;
            }
            const auto target = PathControl(state, card, path, vm);
            const auto content = state.renderer.SettingsContentBounds(vm, WindowBounds(state));
            PlaceEditor(state, edit, target.control_bounds, content,
                target.region == H::SettingsCreateLink && !state.renderer.SettingsContentTransitionPending());
        }
    }
}

bool SyncLinkCreationEdit(AppState& state, HWND edit) {
    if (!state.link_creation) return false;
    const int field = GetDlgCtrlID(edit) - kFirstLinkPathEditId;
    if (field < 0 || field >= 2 * ui::LinkCardCount ||
        state.link_creation->cards[field / 2].edits[field % 2] != edit) return false;
    const int length = GetWindowTextLengthW(edit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(GetWindowTextW(edit, value.data(), length + 1));
    SetPath(state, field / 2, field % 2, std::move(value));
    return true;
}

void ApplyLinkCreationResults(AppState& state, WPARAM identity) {
    if (!state.link_creation) return;
    for (int card = 0; card < ui::LinkCardCount; ++card) {
        auto& form = state.link_creation->cards[card];
        if (!form.mailbox) continue;
        for (auto& result : form.mailbox->Take(identity)) {
            form.pending = false;
            form.result = std::move(result);
            if (!LinkPageVisible(state)) {
                const auto& title = ui::LinkActionLabel(card);
                if (FAILED(form.result->error)) state.notification_toast.ShowError(state.hwnd, title, form.result->message);
                else state.notification_toast.Show(state.hwnd, title, form.result->message, false);
            }
        }
    }
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

void UpdateLinkCreationEditorFont(const AppState& state) {
    if (!state.link_creation) return;
    for (const auto& form : state.link_creation->cards)
        for (HWND edit : form.edits)
            if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(state.editFont), TRUE);
}

void CloseLinkCreation(const AppState& state) {
    if (!state.link_creation) return;
    for (const auto& form : state.link_creation->cards)
        if (form.mailbox) form.mailbox->Close();
}
}
