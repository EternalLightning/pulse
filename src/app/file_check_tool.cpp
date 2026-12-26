// SPDX-License-Identifier: Apache-2.0
#include "file_check_tool.h"

#include "about_info.h"
#include "app_commands.h"
#include "settings_path_edit.h"
#include "app_file_picker.h"
#include "app_state.h"
#include "file_check_gpg.h"
#include "file_check_hash.h"
#include "../common/window_result_mailbox.h"

#include <filesystem>

namespace pulse {
struct FileCheckForm {
    ui::FileCheckView cards;
    ui::FileCheckMotion motion[2];
    HWND edits[2][2]{};
    struct Task {
        std::shared_ptr<WindowResultMailbox<FileCheckHashes>> mailbox;
        std::shared_ptr<std::atomic_bool> cancel;
        bool generate = false;
    } tasks[2];
};

namespace {
using namespace ui;
namespace fsys = std::filesystem;

void Refresh(AppState& state) {
    state.hitTestVmValid = false;
    InvalidateRect(state.hwnd, nullptr, FALSE);
}

bool Signature(const std::wstring& path) {
    const auto extension = fsys::path(path).extension();
    return !_wcsicmp(extension.c_str(), L".sig") || !_wcsicmp(extension.c_str(), L".asc");
}

void StartCheck(AppState& state, int card, int action, std::wstring output) {
    auto& view = state.file_check->cards[card];
    auto& task = state.file_check->tasks[card];
    task.mailbox = std::make_shared<WindowResultMailbox<FileCheckHashes>>(state.hwnd, WM_FILE_CHECK_RESULT);
    task.cancel = std::make_shared<std::atomic_bool>(false);
    task.generate = !card && action == CheckRun;
    const bool english = l10n::effective_language() != l10n::Language::ZhCN;
    const auto value = action == CheckSave ? view.values[view.algorithm] : std::wstring{};
    if (task.generate) view.values = {};
    view.busy = state.worker.EnqueueIo([file = view.file, algorithm = view.algorithm, reference = card ? view.reference : std::wstring{}, output = std::move(output),
                                         task, action, value, english]() {
        FileCheckHashes result;
        try {
            if (*task.cancel) result.message = english ? L"Canceled." : L"已取消。";
            else if (action == CheckSave) result.message = SaveFileCheckHash(file, output, value, english);
            else if (action == CheckSign || Signature(reference)) {
                const bool sign = action == CheckSign;
                result.message = RunFileCheckGpg(file, sign ? output : reference, sign, english, *task.cancel);
            } else result = RunFileCheckHash(file, reference, english, *task.cancel, algorithm);
        } catch (...) {
            result.message = english ? L"Operation failed." : L"操作失败。";
        }
        task.mailbox->Publish(std::move(result));
    });
    view.status = view.busy ? l10n::Pick(L"正在处理…", L"Working…") :
        l10n::Pick(L"无法启动任务。", L"Could not start the task.");
}

constexpr int kFirstCheckPathId = 0x1810;

void SetPath(AppState& state, int card, int index, std::wstring value) {
    auto& view = state.file_check->cards[card];
    auto& path = index ? view.reference : view.file;
    if (view.busy || path == value) return;
    if (!index) {
        if (!card && (view.reference.empty() || view.reference == view.file + L".sig"))
            view.reference = value.empty() ? L"" : value + L".sig";
        view.values = {};
    }
    path = std::move(value);
    view.status.clear();
    Refresh(state);
}

void SubmitCheckPath(AppState& state, int field) {
    ui::HitTestResult hit{};
    hit.sub_index = field / 2;
    hit.index = field == 1 ? CheckSign : CheckRun;
    ActivateFileCheck(state, hit);
}

D2D1_RECT_F WindowBounds(const AppState& state) {
    return D2D1::RectF(0, 0, static_cast<float>(state.compositor.Width()), static_cast<float>(state.compositor.Height()));
}

void ChooseAlgorithm(AppState& state, FileCheckCard& view, D2D1_RECT_F bounds) {
    if (!EnsureMenu(state)) return;
    std::vector<FluentMenuItem> items;
    for (const auto* name : kCheckAlgorithms) {
        auto& item = items.emplace_back();
        item.command = static_cast<int>(items.size());
        item.text = name;
        item.checked = item.command == view.algorithm + 1;
    }
    RECT anchor{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top),
        static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
    MapWindowPoints(state.hwnd, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
    state.menu->SetTheme(state.darkMode, state.accentColor);
    const int selected = state.menu->TrackDropdown(anchor, std::move(items)) - 1;
    if (selected >= 0 && selected < static_cast<int>(std::size(kCheckAlgorithms)) && selected != view.algorithm) {
        view.algorithm = selected;
        view.values = {};
        view.status.clear();
    }
}
} // namespace

bool TickFileCheck(AppState& state, uint64_t now, bool animate) {
    if (!state.file_check) return false;
    auto& form = *state.file_check;
    bool pending = false;
    for (int i = 0; i < 2; ++i)
        pending |= form.motion[i].Tick(form.cards[i], now, animate);
    return pending;
}

void PopulateFileCheck(const AppState& state, ui::WindowViewModel& vm) {
    if (!state.file_check) return;
    vm.settings_file_check = state.file_check->cards;
    const HWND focus = GetFocus();
    for (int i = 0; focus && i < 2; ++i)
        for (int j = 0; j < 2; ++j)
            if (state.file_check->edits[i][j] == focus) vm.settings_file_check[i].focused_path = j;
}

void FocusFileCheckPath(AppState& state, const ui::HitTestResult& hit) {
    if (hit.region != HitTestResult::SettingsFileCheck ||
        (hit.index != CheckFilePath && hit.index != CheckReferencePath)) return;
    if (!state.file_check) state.file_check = std::make_shared<FileCheckForm>();
    const int card = hit.sub_index, index = hit.index == CheckReferencePath;
    if (card < 0 || card > 1 || state.file_check->cards[card].busy) return;
    auto& edit = state.file_check->edits[card][index];
    if (!edit) {
        edit = CreateHostedEdit(state, SettingsPathEditProc<SubmitCheckPath, kFirstCheckPathId>);
        if (!edit) return;
        SetWindowLongPtrW(edit, GWLP_ID, kFirstCheckPathId + 2 * card + index);
        SendMessageW(edit, EM_SETLIMITTEXT, 32767, 0);
    }
    const auto& view = state.file_check->cards[card];
    SetWindowTextW(edit, (index ? view.reference : view.file).c_str());
    const auto content = state.renderer.SettingsContentBounds(BuildVm(state, false), WindowBounds(state));
    PlaceSettingsPathEditor(state, edit, hit.control_bounds, content, !state.renderer.SettingsContentTransitionPending());
    ShowWindow(edit, SW_SHOWNA);
    SetFocus(edit);
    SendMessageW(edit, EM_SETSEL, static_cast<WPARAM>(-1), -1);
    Refresh(state);
}

void LayoutFileCheckEditor(AppState& state) {
    if (!state.file_check) return;
    const auto& vm = state.hitTestVm;
    const HWND focus = GetFocus();
    for (int card = 0; card < 2; ++card) {
        for (int path = 0; path < 2; ++path) {
            const HWND edit = state.file_check->edits[card][path];
            if (!edit) continue;
            if (edit != focus || !vm.settings_open || vm.settings_page != 13 || state.file_check->cards[card].busy) {
                if (edit == focus) SetFocus(state.hwnd);
                if (IsWindowVisible(edit)) ShowWindow(edit, SW_HIDE);
                continue;
            }
            const auto window = WindowBounds(state);
            for (const auto& target : state.renderer.SettingsControls(vm, window)) {
                if (target.region != HitTestResult::SettingsFileCheck || target.sub_index != card ||
                    target.index != (path ? CheckReferencePath : CheckFilePath)) continue;
                PlaceSettingsPathEditor(state, edit, target.control_bounds, state.renderer.SettingsContentBounds(vm, window),
                    !state.renderer.SettingsContentTransitionPending());
                break;
            }
        }
    }
}

bool SyncFileCheckEdit(AppState& state, HWND edit) {
    if (!state.file_check) return false;
    const int field = GetDlgCtrlID(edit) - kFirstCheckPathId;
    if (field < 0 || field >= 4 || state.file_check->edits[field / 2][field % 2] != edit) return false;
    const int length = GetWindowTextLengthW(edit);
    std::wstring value(static_cast<size_t>(length) + 1, L'\0');
    value.resize(GetWindowTextW(edit, value.data(), length + 1));
    SetPath(state, field / 2, field % 2, std::move(value));
    return true;
}

void UpdateFileCheckEditorFont(const AppState& state) {
    if (!state.file_check) return;
    for (const auto& card : state.file_check->edits)
        for (HWND edit : card)
            if (edit) SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(state.editFont), TRUE);
}

void ActivateFileCheck(AppState& state, const ui::HitTestResult& hit) {
    const int card = hit.sub_index, action = hit.index;
    if (card < 0 || card > 1 || action < 0 || action >= CheckActionCount) return;
    if (!state.file_check) state.file_check = std::make_shared<FileCheckForm>();
    auto& view = state.file_check->cards[card];
    if (!view.Enabled(action, card)) return;
    if (action == CheckFilePath || action == CheckReferencePath) return FocusFileCheckPath(state, hit);
    SetFocus(state.hwnd);
    if (action == CheckAlgorithm) {
        ChooseAlgorithm(state, view, hit.control_bounds);
    } else if (action == CheckCancel) {
        *state.file_check->tasks[card].cancel = true;
        view.status = l10n::Pick(L"正在取消…", L"Canceling…");
    } else if (action == CheckCopy) {
        view.status = app::CopyTextToClipboard(state.hwnd, view.values[view.algorithm]) ?
            l10n::Pick(L"已复制。", L"Copied.") : l10n::Pick(L"复制失败。", L"Copy failed.");
    } else if (action == CheckRun || action == CheckSign) {
        StartCheck(state, card, action, action == CheckSign ? view.reference : std::wstring{});
    } else {
        FilePickerSpec picker;
        const fsys::path source(view.file);
        picker.initial_path = source.parent_path().wstring();
        if (action == CheckFile) picker.title = l10n::Pick(L"选择文件", L"Choose file");
        else if (action == CheckReference && card) {
            picker.title = l10n::Pick(L"选择校验文件或签名", L"Choose checksum or signature");
            picker.filters = {{l10n::Pick(L"校验文件和签名", L"Checksums and signatures"),
                L"*.md5;*.sha1;*.sha256;*.sha265;*.sha384;*.sha512;*.sig;*.asc;*SUMS;*.txt"},
                {l10n::Pick(L"所有文件", L"All files"), L"*.*"}};
        } else if (action == CheckReference) {
            picker.mode = PickerMode::Save;
            picker.title = l10n::Pick(L"签名保存位置", L"Signature path");
            const fsys::path signature(view.reference);
            if (signature.has_parent_path()) picker.initial_path = signature.parent_path().wstring();
            picker.filename = signature.filename().wstring();
        } else {
            constexpr const wchar_t* extensions[] = {L".md5", L".sha1", L".sha256", L".sha384", L".sha512"};
            picker.mode = PickerMode::Save;
            picker.filename = source.filename().wstring() + extensions[view.algorithm];
            picker.title = l10n::Pick(L"保存哈希", L"Save hash");
        }
        std::wstring path;
        if (!PickPulsePath(state, state.hwnd, std::move(picker), path, {}, false)) return;
        if (action == CheckSave) StartCheck(state, card, action, std::move(path));
        else SetPath(state, card, action == CheckReference, std::move(path));
    }
    Refresh(state);
}

void ApplyFileCheck(AppState& state, WPARAM identity) {
    if (!state.file_check) return;
    for (int i = 0; i < 2; ++i) {
        auto& task = state.file_check->tasks[i];
        if (!task.mailbox) continue;
        for (auto& result : task.mailbox->Take(identity)) {
            auto& view = state.file_check->cards[i];
            view.busy = false;
            view.status = std::move(result.message);
            if (task.generate) view.values = std::move(result.values);
            task = {};
            Refresh(state);
        }
    }
}

void CloseFileCheck(const AppState& state) {
    if (!state.file_check) return;
    for (const auto& task : state.file_check->tasks) {
        if (task.cancel) *task.cancel = true;
        if (task.mailbox) task.mailbox->Close();
    }
}
} // namespace pulse
