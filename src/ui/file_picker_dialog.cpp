// SPDX-License-Identifier: Apache-2.0
#include "file_picker_dialog.h"
#include "header_sort.h"

#include "animation_clock.h"
#include "breadcrumb_layout.h"
#include "dialog_keyboard.h"
#include "details_column_menu.h"
#include "dialog_style.h"
#include "edit_host.h"
#include "file_name_edit_paste.h"
#include "empty_state_layout.h"
#include "file_conflict_prompt.h"
#include "file_operation_dialog.h"
#include "file_picker_basket.h"
#include "file_picker_commands.h"
#include "file_picker_listing.h"
#include "file_picker_tree.h"
#include "file_row_tooltip.h"
#include "file_view_menu.h"
#include "fluent_menu.h"
#include "typography.h"
#include "toolbar_layout.h"
#include "toolbar_icons.h"
#include "ui_renderer.h"
#include "window_helpers.h"
#include "../common/display_path.h"
#include "../common/file_name.h"
#include "../common/file_operation_error.h"
#include "../common/localization.h"
#include "../common/windows_compat.h"
#include "../fs/fs_enum.h"
#include "../ops/clipboard.h"
#include "../ops/picker_file_operations.h"
#include "../common/resource_ids.h"
#include "../model/places.h"

#include <commctrl.h>
#include <shlobj.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cwctype>
#include <memory>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace pulse::ui {
namespace {
constexpr std::wstring PickerButtonText(std::wstring_view label) {
    std::wstring result;
    for (size_t i = 0; i < label.size(); ++i) {
        const bool parentheses = i + 3 < label.size() &&
            ((label[i] == L'(' && label[i + 3] == L')') || (label[i] == L'（' && label[i + 3] == L'）'));
        if (parentheses && label[i + 1] == L'&' && label[i + 2] != L'&') {
            while (!result.empty() && result.back() == L' ') result.pop_back();
            i += 3;
        } else if (label[i] == L'&' && i + 1 < label.size() && label[i + 1] != L' ') {
            result += label[++i];
        } else {
            result += label[i];
        }
    }
    return result;
}

static_assert(PickerButtonText(L"选择文件夹(&S)") == L"选择文件夹");
static_assert(PickerButtonText(L"&Save && Close") == L"Save & Close");


using l10n::Get;
using l10n::StringId;
constexpr wchar_t kPickerClass[] = L"PulseFilePicker";
constexpr wchar_t kPickerSizeKey[] = L"Software\\Pulse";
constexpr wchar_t kOpenPickerSizeValue[] = L"OpenFilePickerSizeDip";
constexpr UINT_PTR kWatchTimer = 1;
constexpr UINT_PTR kFrameTimer = 2;
constexpr UINT_PTR kFileTooltipTimer = 3;
constexpr UINT kPublishSnapshot = WM_APP + 0x3A;
constexpr float kMinimumWidth = 500.0f, kMinimumHeight = 372.0f;

SIZE PreferredSize(PickerMode mode) {
    if (mode != PickerMode::Open) return {1000, 680};
    SIZE size{};
    DWORD bytes = sizeof(size);
    if (RegGetValueW(HKEY_CURRENT_USER, kPickerSizeKey, kOpenPickerSizeValue, RRF_RT_REG_BINARY,
            nullptr, &size, &bytes) == ERROR_SUCCESS && bytes == sizeof(size) &&
        size.cx > 0 && size.cx <= MAXWORD && size.cy > 0 && size.cy <= MAXWORD) return size;
    return {1120, 760};
}

enum Control {
    None, Close, Back, Forward, Up, RefreshLocation, Address,
    ToolbarFirst, ToolbarLast = ToolbarFirst + static_cast<int>(kPickerToolbar.size()) - 1,
    Sort, Group, QueryToggle, View, Query, Locations,
    Files, RenameName, BasketMenu, Name, Filter, WindowsDialog, CustomButton, Cancel, Primary, Count
};

constexpr StringId ViewToolLabel(Control control) {
    switch (control) {
    case Sort: return StringId::ToolbarSort;
    case Group: return StringId::ToolbarGroup;
    case QueryToggle: return StringId::ToolbarFilter;
    case View: return StringId::View;
    default: return {};
    }
}

constexpr const wchar_t* ViewToolGlyph(Control control) {
    return control == Sort ? L"\xE8CB" : control == Group ? L"\xF168" : L"\xE71C";
}

PickerCommand ToolbarCommand(int id) {
    if (id < ToolbarFirst || id > ToolbarLast) return PickerCommand::None;
    return kPickerToolbar[static_cast<size_t>(id - ToolbarFirst)];
}

std::wstring EditValue(HWND edit) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(edit)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(edit, text.data(), static_cast<int>(text.size()))));
    return text;
}

std::wstring_view Trim(std::wstring_view text) {
    while (!text.empty() && std::iswspace(text.front())) text.remove_prefix(1);
    while (!text.empty() && std::iswspace(text.back())) text.remove_suffix(1);
    return text;
}

std::wstring FilenameQuery(std::wstring_view text) {
    text = Trim(text);
    if (text.find_first_of(L"\"\\/:") != text.npos) return {};
    return std::wstring(text);
}

std::wstring ResolvePath(std::wstring_view folder, std::wstring_view input) {
    input = Trim(input);
    if (input.empty()) return {};
    std::wstring target(input);
    std::replace(target.begin(), target.end(), L'/', L'\\');
    if (target.starts_with(L"\\\\.\\")) return {};
    const bool has_drive = target.size() >= 2 && target[1] == L':';
    if (has_drive) {
        if (target.size() == 2) target += L'\\';
        if (target[2] != L'\\') return {};
    } else if (!target.starts_with(L"\\\\")) {
        if (target.starts_with(L'\\')) {
            if (folder.size() < 3 || folder[1] != L':') return {};
            target.insert(0, folder.substr(0, 2));
        } else {
            if (folder.empty()) return {};
            if (folder.back() != L'\\') target.insert(0, 1, L'\\');
            target.insert(0, folder);
        }
    }
    return path::FriendlyPathText(fs::NormalizePath(std::move(target)));
}

std::wstring UpDirectory(const std::wstring& directory) {
    if (fs::IsVirtualPath(directory)) return {};
    if (directory.starts_with(L"\\\\")) {
        const size_t host_end = directory.find(L'\\', 2);
        if (host_end == std::wstring::npos || host_end + 1 == directory.size()) return {};
        const size_t share_end = directory.find(L'\\', host_end + 1);
        if (share_end == std::wstring::npos || share_end + 1 == directory.size()) return directory.substr(0, host_end);
    }
    auto parent = path::FriendlyPathText(fs::ParentPath(directory));
    return parent == directory ? std::wstring{} : parent;
}

bool ParseNames(std::wstring_view text, bool multiple, std::vector<std::wstring>& names) {
    text = Trim(text);
    if (text.empty()) return false;
    if (text.find(L'"') == std::wstring_view::npos) {
        names.emplace_back(text);
        return true;
    }
    while (!text.empty()) {
        if (text.front() != L'"' || (!multiple && !names.empty())) return false;
        const size_t end = text.find(L'"', 1);
        if (end < 2 || end == std::wstring_view::npos) return false;
        names.emplace_back(text.substr(1, end - 1));
        text.remove_prefix(end + 1);
        if (!text.empty() && !std::iswspace(text.front())) return false;
        text = Trim(text);
    }
    return true;
}

class PickerWindow {
public:
    PickerWindow(const FilePickerSpec& spec, bool dark, D2D1_COLOR_F accent)
        : spec_(spec), accent_(accent), dark_(dark), has_name_(spec.mode != PickerMode::Folder),
          multiple_(spec.mode != PickerMode::Save && spec.allow_multiselect),
          basket_enabled_(spec.mode == PickerMode::Open && multiple_ && spec.cross_folder_selection),
          basket_(static_cast<bool>(spec.on_snapshot)) {
        const auto action = spec.mode == PickerMode::Folder ? StringId::PickerSelectFolder
            : spec.mode == PickerMode::Save ? StringId::PickerSave : StringId::Open;
        primary_label_ = PickerButtonText(spec.ok_button_label);
        if (primary_label_.empty()) primary_label_ = Get(action);
        title_ = spec.title.empty() ? Get(action) : spec.title;
        cancel_label_ = Get(StringId::Cancel);
        windows_label_ = Get(StringId::PickerWindowsDialog);
        name_label_ = spec.file_name_label.empty() ? Get(StringId::PickerFileName) : spec.file_name_label;
        file_view_.show_item_actions = false;
        file_view_.embedded_picker = true;
        file_view_.selected_indices = &selection_;
        if (has_name_ && !spec.filters.empty())
            applied_filter_ = filter_index_ = std::min(spec.filter_index, spec.filters.size() - 1);
    }

    ~PickerWindow() {
        if (file_operation_ && !file_operation_->Cancel(*operations_)) {
            while (!file_operation_->ready.load(std::memory_order_acquire)) {
                MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
                MSG message{};
                PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
            }
        }
        if (operations_) operations_->Manager().Stop();
        if (window_) DestroyWindow(window_);
        if (font_) DeleteObject(font_);
        if (edit_brush_) DeleteObject(edit_brush_);
    }

    bool Show(HWND source, FilePickerResult& result) {
        source_ = source;
        const HMONITOR target_monitor = MonitorFromWindow(source, MONITOR_DEFAULTTONEAREST);
        UINT dpi = 0, vertical_dpi = 0;
        if (FAILED(GetDpiForMonitor(target_monitor, MDT_EFFECTIVE_DPI, &dpi, &vertical_dpi)) || !dpi)
            dpi = compat::WindowDpi(source ? source : GetDesktopWindow());
        scale_ = dpi / 96.0f;
        WNDCLASSEXW existing{sizeof(existing)};
        const auto instance = GetModuleHandleW(nullptr);
        if (!GetClassInfoExW(instance, kPickerClass, &existing)) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.hInstance = instance;
            wc.lpfnWndProc = WindowProc;
            wc.lpszClassName = kPickerClass;
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.style = CS_DBLCLKS;
            if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        }
        MONITORINFO monitor{sizeof(monitor)};
        const bool has_work_area = GetMonitorInfoW(target_monitor, &monitor) != FALSE;
        const int work_width = static_cast<int>(monitor.rcWork.right - monitor.rcWork.left);
        const int work_height = static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top);
        const auto preferred = PreferredSize(spec_.mode);
        RECT source_bounds{};
        if (spec_.cover_source) GetWindowRect(source, &source_bounds);
        // Cover the native surface at startup without changing its visibility or input queue.
        const int preferred_width = std::max(Pixels(std::max(kMinimumWidth, static_cast<float>(preferred.cx))),
            static_cast<int>(source_bounds.right - source_bounds.left));
        const int preferred_height = std::max(Pixels(std::max(kMinimumHeight, static_cast<float>(preferred.cy))),
            static_cast<int>(source_bounds.bottom - source_bounds.top));
        const int width = work_width > 0 ? std::min(preferred_width, work_width) : preferred_width;
        const int height = work_height > 0 ? std::min(preferred_height, work_height) : preferred_height;
        const DWORD window_style = WS_EX_NOREDIRECTIONBITMAP |
            (spec_.external_handoff && !spec_.cover_source ? WS_EX_APPWINDOW : WS_EX_TOOLWINDOW);
        if (!CreateWindowExW(window_style, kPickerClass, title_.c_str(),
            WS_POPUP | WS_SYSMENU | WS_THICKFRAME, has_work_area ? monitor.rcWork.left : CW_USEDEFAULT,
            has_work_area ? monitor.rcWork.top : CW_USEDEFAULT,
            width, height, spec_.modal_owner ? source : nullptr, nullptr, instance, this)) return false;
        CenterOwnedWindow(window_, source, width, height);
        if (spec_.should_close && spec_.should_close()) return false;
        if (!SetTimer(window_, kWatchTimer, 80, nullptr)) return false;
        ModalOwnerScope modal(spec_.modal_owner ? source : nullptr);
        modal_owner_ = modal.DisabledOwner();
        tree_.Initialize(window_, spec_.visibility, static_cast<bool>(spec_.current_pulse_directory), spec_.load_places);
        StartLoad(spec_.initial_path);
        if (spec_.external_handoff) UpdateExternalZOrder();
        ShowDialogWithFade(window_, spec_.external_handoff ? SW_SHOWNOACTIVATE : SW_SHOW);
        Layout();
        if (!spec_.cover_source || GetForegroundWindow() == source_) SetForegroundWindow(window_);
        if (spec_.external_handoff) UpdateExternalZOrder();
        if (!spec_.external_handoff || Render()) ReportReady();
        else first_frame_deadline_ = GetTickCount64() + 2500;
        MSG message{};
        while (!done_ && GetModalMessage(message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (window_ && !done_) FinishClose(pending_close_.value_or(false));
        if (accepted_) result = std::move(result_);
        return accepted_;
    }

private:
    float Px(float dip) const { return ScaleDip(scale_, dip); }
    int Pixels(float dip) const { return static_cast<int>(std::lround(Px(dip))); }

    SIZE SizeInDips() const {
        RECT bounds{};
        if (!GetWindowRect(window_, &bounds)) return {};
        return {std::lround((bounds.right - bounds.left) / static_cast<double>(scale_)),
            std::lround((bounds.bottom - bounds.top) / static_cast<double>(scale_))};
    }

    const D2D1_RECT_F& Bounds(Control id) const { return controls_[id]; }
    void Invalidate() const { if (window_) InvalidateRect(window_, nullptr, FALSE); }
    void UpdateHover(float x, float y) {
        pointer_ = D2D1::Point2F(x, y);
        const auto hovered = Hit(x, y);
        const int chip = HitBasketChip(x, y);
        if (hovered == hover_ && chip == hovered_basket_chip_) return;
        hover_ = hovered;
        hovered_basket_chip_ = chip;
        hover_started_ = GetTickCount64();
        tooltip_painted_ = false;
    }
    void ClearHover() {
        ClearFileTooltip();
        hover_ = None;
        hovered_basket_chip_ = -1;
        pointer_.reset();
    }
    size_t Size() const { return file_view_.EntryCount(); }
    const fs::DirEntry& SourceEntry(int index) const {
        return (*file_view_.snapshot)[static_cast<size_t>(index)];
    }
    const fs::DirEntry& EntryAt(int row) const {
        return SourceEntry(file_view_.SourceIndex(row));
    }
    int FindRow(const auto& matches) const {
        for (int row = 0; row < static_cast<int>(Size()); ++row)
            if (matches(EntryAt(row))) return row;
        return -1;
    }
    std::vector<int> SelectedRows() const {
        std::vector<int> rows;
        rows.reserve(selection_.size());
        for (const int source : selection_) rows.push_back(file_view_.ViewIndex(source));
        std::sort(rows.begin(), rows.end());
        return rows;
    }
    float Viewport() const { return std::max(0.0f, rows_.bottom - rows_.top); }
    bool HorizontalList() const { return file_view_.view_mode == ViewMode::List; }
    float ScrollExtent() const { return HorizontalList() ? rows_.right - rows_.left : Viewport(); }
    ViewLayout FileLayout(float offset) const {
        return file_renderer_.MakeFileLayout(file_view_, rows_, HorizontalList() ? offset : 0.0f,
            HorizontalList() ? 0.0f : offset);
    }
    float Maximum() const {
        const auto layout = FileLayout(0);
        return HorizontalList() ? layout.MaxScrollX() : layout.MaxScrollY();
    }
    bool CanPick(bool during_projection = false) const {
        // The bridge receives the picker HWND in ReportReady. Early Enter must
        // not publish a snapshot or submit a candidate with a null window.
        return (!spec_.on_snapshot || ready_) && (!request_ || (during_projection && request_->project_only)) &&
            loaded_ && !waiting_ && !file_operation_ && !submit_locked_;
    }
    bool HasFilter() const { return has_name_ && !spec_.filters.empty(); }
    FileGrouping ActiveGrouping() const {
        return directory_.empty() ? FileGrouping{} :
            ResolveFileGrouping(file_view_.view_mode, order_.group_mode, order_.sort_column,
                order_.sort_direction, order_.group_direction);
    }

    bool LoadingFiles() const { return request_ && !request_->reproject_view; }

    void RestoreOrderAndFilter() {
        order_.sort_column = file_view_.sort_column;
        order_.sort_direction = file_view_.sort_direction;
        order_.secondary_sort = file_view_.secondary_sort;
        order_.group_mode = file_view_.group_mode;
        order_.group_direction = file_view_.group_direction;
        filter_index_ = applied_filter_;
    }

    const std::wstring& AddressDirectory() const {
        return loaded_ ? directory_ : initial_directory_;
    }

    void RestoreAddressText() {
        const auto& directory = AddressDirectory();
        const auto display = directory.empty() ? Get(StringId::ThisPc) :
            directory == model::MakeRecentPath() ? Get(StringId::Recent) : directory;
        SetWindowTextW(address_, display.c_str());
        if (GetFocus() == address_) SendMessageW(address_, EM_SETSEL, 0, -1);
        LayoutAddress();
    }

    void LayoutAddress() {
        LayoutBreadcrumbs(&compositor_, Bounds(Address), scale_, Px(4), AddressDirectory(), {}, breadcrumbs_);
        breadcrumb_hover_.resize(breadcrumbs_.size());
        if (address_editing_) LayoutEdit(address_, Bounds(Address));
    }

    int HitBreadcrumb(float x, float y) const {
        return address_editing_ ? -1 : HitBreadcrumbSegment(breadcrumbs_, x, y);
    }

    void BeginAddressEdit() {
        if (!Enabled(Address)) return;
        focus_ = Address;
        if (!address_editing_) {
            address_editing_ = true;
            RestoreAddressText();
        }
        SetFocus(address_);
        SendMessageW(address_, EM_SETSEL, 0, -1);
        Invalidate();
    }

    void EndAddressEdit(bool restore_focus = true) {
        if (!std::exchange(address_editing_, false)) return;
        if (restore_focus) SetFocus(window_);
        ShowWindow(address_, SW_HIDE);
        Invalidate();
    }

    struct FolderChange {
        std::wstring directory;
        std::wstring reveal;
        PickerNavigation navigation;
        bool reselect;
    };

    FilePickerSnapshot Snapshot() const {
        FilePickerSnapshot snapshot{fs::IsVirtualPath(directory_) ? last_filesystem_directory_ : directory_,
            EditValue(filename_), filter_index_, {}};
        if (basket_enabled_) {
            snapshot.selections = basket_.Paths();
            if (snapshot.filename.empty()) {
                const std::wstring prefix = directory_.ends_with(L'\\') ? directory_ : directory_ + L'\\';
                for (const auto& path : snapshot.selections) {
                    std::wstring_view name = path;
                    if (path.size() > prefix.size() && pulse::path::EqualInsensitive(
                            name.substr(0, prefix.size()), prefix) &&
                        name.find(L'\\', prefix.size()) == name.npos)
                        name.remove_prefix(prefix.size());
                    const bool quoted = snapshot.selections.size() > 1;
                    if (snapshot.filename.size() + name.size() + (quoted ? 3 : 0) > ipc::picker::kMaxStringUnits) break;
                    if (!snapshot.filename.empty()) snapshot.filename += L' ';
                    if (quoted) snapshot.filename += L'"';
                    snapshot.filename += name;
                    if (quoted) snapshot.filename += L'"';
                }
            }
        } else {
            for (const int row : SelectedRows()) snapshot.selections.push_back(EntryPath(row));
        }
        return snapshot;
    }

    void QueueSnapshot() {
        if (!spec_.on_snapshot || !ready_ || !loaded_ || done_ || pending_close_ || snapshot_queued_) return;
        snapshot_queued_ = PostMessageW(window_, kPublishSnapshot, 0, 0) != FALSE;
        if (!snapshot_queued_) PublishSnapshot();
    }

    void PublishSnapshot() {
        snapshot_queued_ = false;
        if (!spec_.on_snapshot || done_ || pending_close_) return;
        auto snapshot = Snapshot();
        if (published_snapshot_ == snapshot) return;
        published_snapshot_ = snapshot;
        spec_.on_snapshot(snapshot);
    }

    void StartLoad(std::wstring directory, PickerNavigation navigation = PickerNavigation::Navigate,
                   std::wstring reveal = {}, bool reselect = false,
                   bool approved = false, bool reproject_view = false) {
        if (waiting_ || file_operation_ || (folder_change_ && !approved)) return;
        CancelColumnPress();
        ClearFileTooltip();
        if (ready_ && !approved && directory != directory_ && !fs::IsVirtualPath(directory) && spec_.begin_folder_change) {
            if (!spec_.begin_folder_change(Snapshot(), directory)) return;
            folder_change_ = FolderChange{std::move(directory), std::move(reveal), navigation, reselect};
            Invalidate();
            return;
        }
        FinishRename(false);
        rename_click_due_ = 0;
        view_wheel_accum_ = 0;
        reveal_name_ = std::move(reveal);
        reselect_reveal_ = reselect;
        if (request_) request_->cancelled.store(true, std::memory_order_relaxed);
        request_.reset();
        navigation_target_.reset();
        auto request = std::make_shared<ListingRequest>();
        request->window = window_;
        request->directory = std::move(directory);
        request->mode = spec_.mode;
        request->visibility = spec_.visibility;
        request->navigation = navigation;
        request->query = query_;
        request->filename_query = filename_query_;
        request->catalog = tree_.Catalog();
        request->folder_sort = spec_.folder_sort;
        const auto destination = !reproject_view && request->directory != directory_
            ? path::FriendlyPathText(fs::NormalizePath(request->directory)) : directory_;
        if (spec_.folder_view && (!loaded_ || destination != directory_)) {
            request->folder_view = spec_.folder_view(destination);
            request->folder_view->mode = PickerViewMode(request->folder_view->mode);
        }
        const auto& view = request->folder_view;
        request->sort_column = view ? view->sort_column : order_.sort_column;
        request->sort_direction = view ? view->sort_direction : order_.sort_direction;
        request->secondary_sort = view ? view->secondary_sort : order_.secondary_sort;
        if (!request->directory.empty()) request->grouping = view ?
            ResolveFileGrouping(view->mode, view->group_mode, view->sort_column,
                view->sort_direction, view->group_direction) : ActiveGrouping();
        request->reproject_view = reproject_view;
        request->project_only = reproject_view && filter_index_ == applied_filter_;
        if (request->project_only) {
            request->base = file_view_.snapshot;
            request->type_filtered = type_filtered_;
        }
        if (HasFilter()) request->filter = spec_.filters[filter_index_].pattern;
        notice_.clear();
        pressed_row_ = last_clicked_row_ = -1;
        if (!reproject_view) scroll_.Reset();
        ScheduleFrame();
        if (!loaded_) initial_directory_ = request->directory;
        if (SubmitPickerListing(request)) {
            if (loaded_ && destination != directory_) {
                navigation_target_ = destination;
                using enum PickerNavigation;
                file_view_.navigation_motion = navigation == Back || navigation == Parent ? SurfaceMotion::Backward :
                    navigation == Forward || navigation == IntoFolder ? SurfaceMotion::Forward : SurfaceMotion::Fade;
            }
            request_ = std::move(request);
            if (!loaded_) RestoreAddressText();
        } else {
            if (!reproject_view) file_surface_.Reset();
            initial_directory_.clear();
            RestoreOrderAndFilter();
            QueueSnapshot();
            RestoreAddressText();
            notice_ = Get(StringId::DirectoryWorkerStartFailed);
        }
        Invalidate();
    }

    void RefreshProjection() {
        if (file_view_.snapshot && !folder_change_ && !LoadingFiles())
            StartLoad(directory_, PickerNavigation::Navigate, {}, false, true, true);
    }

    void ApplyListing() {
        if (!request_ || !request_->ready.load(std::memory_order_acquire)) return;
        auto request = std::move(request_);
        navigation_target_.reset();
        initial_directory_.clear();
        if (!request->succeeded) {
            if (!request->reproject_view) file_surface_.Reset();
            RestoreOrderAndFilter();
            QueueSnapshot();
            RestoreAddressText();
            notice_ = Get(StringId::DirectoryUnavailable);
            Invalidate();
            return;
        }
        const bool same_directory = loaded_ && directory_ == request->directory;
        const bool recent = request->directory == model::MakeRecentPath();
        const auto entry_key = [recent](const fs::DirEntry& entry) -> const std::wstring& {
            return recent ? entry.full_path : entry.name;
        };
        std::set<std::wstring> selections;
        std::optional<std::wstring> cursor_name, first_name;
        float first_delta = 0.0f;
        if (same_directory && request->reproject_view && Size() && rows_.bottom > rows_.top) {
            if (cursor_ >= 0) cursor_name = entry_key(EntryAt(cursor_));
            const auto layout = FileLayout(offset_);
            const int first = layout.VisibleRange().first;
            if (first >= 0 && static_cast<size_t>(first) < Size()) {
                first_name = entry_key(EntryAt(first));
                const auto item = layout.ItemRect(first);
                first_delta = HorizontalList() ? item.left - rows_.left : item.top - rows_.top;
            }
        }
        if (same_directory) {
            if (reselect_reveal_) selections.insert(reveal_name_);
            else for (const int source : selection_) selections.insert(entry_key(SourceEntry(source)));
        }
        if (loaded_ && !same_directory) {
            switch (request->navigation) {
            case PickerNavigation::Back:
                forward_history_.push_back(directory_);
                back_history_.pop_back();
                break;
            case PickerNavigation::Forward:
                back_history_.push_back(directory_);
                forward_history_.pop_back();
                break;
            case PickerNavigation::Navigate:
            case PickerNavigation::IntoFolder:
            case PickerNavigation::Parent:
                back_history_.push_back(directory_);
                forward_history_.clear();
                break;
            }
        }
        directory_ = std::move(request->directory);
        if (!fs::IsVirtualPath(directory_)) last_filesystem_directory_ = directory_;
        type_filtered_ = request->type_filtered;
        query_error_ = std::move(request->query_error);
        file_view_.snapshot = std::move(request->base);
        file_view_.filter_map = std::make_shared<const PaneViewModel::FilterMap>(std::move(request->projection.indices));
        file_view_.source_to_view = std::make_shared<const PaneViewModel::FilterMap>(
            std::move(request->projection.source_to_view));
        file_view_.date_groups = std::make_shared<const std::vector<DateGroup>>(std::move(request->projection.groups));
        file_view_.path = directory_;
        file_view_.date_column_label = recent ? Get(StringId::ColumnRecentOpened) : std::wstring{};
        file_view_.is_file_system = !directory_.empty() && !fs::IsVirtualPath(directory_);
        file_view_.view_generation = request->token;
        if (request->reproject_view) file_view_.picker_projection_revision = request->token;
        filtered_ = request->filtered;
        applied_filter_ = filter_index_;
        if (!loaded_) tree_.MarkInitialDirectory(directory_, Animate());
        loaded_ = true;
        ScheduleFrame();
        selection_.clear();
        cursor_ = anchor_ = -1;
        pressed_row_ = last_clicked_row_ = -1;
        offset_ = 0.0f;
        scroll_.Reset();
        file_view_.sort_column = request->sort_column;
        file_view_.sort_direction = request->sort_direction;
        file_view_.secondary_sort = request->secondary_sort;
        file_view_.group_mode = order_.group_mode;
        file_view_.group_direction = order_.group_direction;
        if (auto& view = request->folder_view; view) {
            order_.sort_column = view->sort_column;
            order_.sort_direction = view->sort_direction;
            order_.secondary_sort = view->secondary_sort;
            file_view_.group_mode = order_.group_mode = view->group_mode;
            file_view_.group_direction = order_.group_direction = view->group_direction;
            if (file_view_.view_mode != view->mode) {
                file_view_.view_mode = view->mode;
                file_view_.view_mode_direct = false;
                ++file_view_.view_mode_revision;
                Layout();
            }
        }
        if (!same_directory) {
            // Takeover hosts read the app's preferences, but must not write a stale copy back.
            const auto saved = folder_columns_.find(directory_);
            if (saved != folder_columns_.end()) {
                file_view_.details_column_dividers = saved->second.dividers;
                file_view_.details_columns = saved->second.columns;
            } else if (auto& view = request->folder_view; view) {
                file_view_.details_column_dividers = view->column_dividers;
                file_view_.details_columns = std::move(view->columns);
            } else {
                file_view_.details_column_dividers = {};
                file_view_.details_columns = {};
            }
        }
        prefix_.clear();
        RestoreAddressText();
        if (!selections.empty()) {
            for (int row = 0; row < static_cast<int>(Size()) && !selections.empty(); ++row) {
                if (!selections.erase(entry_key(EntryAt(row)))) continue;
                selection_.insert(file_view_.SourceIndex(row));
                if (cursor_ < 0) cursor_ = anchor_ = row;
            }
        }
        if (basket_enabled_) {
            if (!same_directory) context_selection_ = false;
            RestoreBasketRows();
        }
        if (filename_from_selection_) {
            if (selection_.empty() || SourceEntry(*selection_.begin()).is_dir) SetFilename({}, false);
            else UpdateFilenameFromSelection();
        }
        if (!reveal_name_.empty()) {
            const int found = FindRow([&](const fs::DirEntry& entry) {
                return entry.name == reveal_name_;
            });
            reveal_name_.clear();
            if (found >= 0) {
                cursor_ = found;
                if (spec_.mode == PickerMode::Open && selection_.empty() && EditValue(filename_).empty())
                    Select(cursor_, false, false);
            }
        }
        if (cursor_name || first_name) {
            const auto layout = FileLayout(0);
            for (int row = 0; row < static_cast<int>(Size()); ++row) {
                const auto& name = entry_key(EntryAt(row));
                if (cursor_name && *cursor_name == name) cursor_ = anchor_ = row;
                if (first_name && *first_name == name) {
                    const auto item = layout.ItemRect(row);
                    offset_ = std::clamp((HorizontalList() ? item.left - rows_.left : item.top - rows_.top) -
                        first_delta, 0.0f, Maximum());
                }
            }
        } else if (cursor_ >= 0) RevealCursor();
        if (request->query != query_ || request->filename_query != filename_query_ ||
            (!query_.empty() && request->catalog != tree_.Catalog()) ||
            request->sort_column != order_.sort_column ||
            request->sort_direction != order_.sort_direction ||
            request->secondary_sort != order_.secondary_sort ||
            request->grouping != ActiveGrouping()) RefreshProjection();
        QueueSnapshot();
        Invalidate();
    }

    void CloseWindow(bool accepted = false) {
        FinishRename(false);
        if (done_ || pending_close_) return;
        if (spec_.defer_hide && spec_.defer_hide(window_, accepted)) {
            pending_close_ = accepted;
            SetWaiting(true);
            Invalidate();
            return;
        }
        FinishClose(accepted);
    }

    void FinishClose(bool accepted) {
        accepted_ = accepted;
        done_ = true;
        menu_.Dismiss();
        if (request_) request_->cancelled.store(true, std::memory_order_relaxed);
        frame_.Cancel(window_);
        KillTimer(window_, kWatchTimer);
        KillTimer(window_, kFrameTimer);
        HideComposedDialog(window_, modal_owner_);
        DestroyWindow(window_);
    }

    void UpdateExternalZOrder() {
        const HWND foreground = GetForegroundWindow();
        const HWND foreground_root = foreground ? GetAncestor(foreground, GA_ROOTOWNER) : nullptr;
        const bool picker_active = foreground == window_ || foreground_root == window_;
        const HWND source_root = source_ ? GetAncestor(source_, GA_ROOTOWNER) : nullptr;
        const bool source_active = spec_.cover_source
            ? source_ && IsWindowEnabled(source_) && (foreground == source_ || foreground == source_root)
            : source_root && foreground_root == source_root;
        const bool topmost = (GetWindowLongPtrW(window_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        const bool raise = source_active || (picker_active && source_ &&
            (GetWindowLongPtrW(source_, GWL_EXSTYLE) & WS_EX_TOPMOST));
        // Preserve the native owner's Z order even when Windows declines foreground transfer.
        if (topmost != raise || (source_active && foreground != last_handoff_foreground_)) {
            constexpr UINT flags = SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
            if (!SetWindowPos(window_, raise ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, flags)) return;
        }
        last_handoff_foreground_ = foreground;
    }

    void ReportReady() {
        ready_ = true;
        if (!spec_.external_handoff || GetForegroundWindow() == window_) FocusInitialControl();
        if (spec_.on_ready) spec_.on_ready(window_);
        QueueSnapshot();
    }

    void FocusInitialControl() {
        if (initial_focus_) return;
        initial_focus_ = true;
        SetFocus(filename_ ? filename_ : window_);
        if (filename_) SendMessageW(filename_, EM_SETSEL, 0, -1);
    }

    void Watch() {
        if (pending_close_) {
            if (!spec_.defer_hide(window_, *pending_close_)) FinishClose(*pending_close_);
            return;
        }
        if (spec_.external_handoff) UpdateExternalZOrder();
        if (first_frame_deadline_) {
            if (Render()) {
                first_frame_deadline_ = 0;
                ReportReady();
            } else if (GetTickCount64() >= first_frame_deadline_) {
                CloseWindow();
                return;
            }
        }
        if (file_prompt_open_) return;
        if (file_operation_ && spec_.should_close && spec_.should_close()) {
            if (CancelFileOperation()) CloseWindow();
            return;
        }
        ApplyFileOperation();
        if (done_) return;
        if (file_operation_ && !cancel_after_operation_) {
            auto& manager = operations_->Manager();
            if (const auto pending = manager.PendingDeleteConfirmation(); pending && pending->plan.origin == ops::DeleteOrigin::Undo) {
                auto prompt = BuildDeleteConfirmationSpec(*pending);
                const auto token = pending->token;
                prompt.still_valid = [this, &manager, token] {
                    const auto active = manager.PendingDeleteConfirmation();
                    return active && active->token == token && !done_ && !cancel_after_operation_ &&
                        (!spec_.should_close || !spec_.should_close());
                };
                file_prompt_open_ = true;
                const bool accept = ShowConfirmDialog(window_, prompt, dark_, accent_);
                file_prompt_open_ = false;
                manager.ResolveDeleteConfirmation(token, accept);
                return;
            }
            if (auto conflict = manager.PendingConflict(); conflict && conflict->token != conflict_token_) {
                conflict_token_ = conflict->token;
                const auto still_valid = std::move(conflict->still_valid);
                conflict->still_valid = [this, still_valid] {
                    return !done_ && !cancel_after_operation_ &&
                        (!spec_.should_close || !spec_.should_close()) && (!still_valid || still_valid());
                };
                file_prompt_open_ = true;
                const auto decision = PromptFileConflict(window_, *conflict, dark_, accent_);
                if (const auto* single = std::get_if<ConflictDialogResult>(&decision))
                    manager.ResolveConflict(conflict->token, single->choice, single->apply_to_all);
                else
                    manager.ResolveConflicts(conflict->token, std::get<std::vector<ops::ConflictResolution>>(decision));
                file_prompt_open_ = false;
                return;
            }
        }
        ApplyListing();
        ApplyTreeListing();
        if (folder_change_ && spec_.poll_folder_change) {
            if (const auto allowed = spec_.poll_folder_change()) {
                auto change = std::exchange(folder_change_, std::nullopt);
                if (*allowed) StartLoad(std::move(change->directory), change->navigation, std::move(change->reveal),
                                        change->reselect, true);
                else { RestoreAddressText(); Invalidate(); }
            }
        }
        if (operations_ && !file_operation_) {
            const auto errors = operations_->Manager().DrainShellLaunchErrors();
            if (!errors.empty()) {
                notice_ = errors.back();
                Invalidate();
            }
        }
        if (waiting_ && spec_.poll_submit) {
            if (auto reply = spec_.poll_submit()) {
                if (reply->accepted) { CloseWindow(!cancelling_); return; }
                SetWaiting(false);
                cancelling_ = false;
                submit_locked_ = !reply->retry_allowed;
                notice_ = reply->error.empty() && !reply->silent ? Get(StringId::PickerSubmitFailed) : std::move(reply->error);
                Invalidate();
            }
        }
        if (!file_operation_ && spec_.should_close && spec_.should_close()) CloseWindow();
    }

    bool CancelFileOperation() {
        if (!file_operation_) return true;
        if (!file_operation_->ready.load(std::memory_order_acquire)) {
            if (cancel_after_operation_) return false;
            if (!file_operation_->Cancel(*operations_)) {
                cancel_after_operation_ = true;
                Invalidate();
                return false;
            }
        }
        file_operation_.reset();
        return true;
    }

    void CancelPicker() {
        if (pending_close_) return;
        FinishRename(false);
        if (!CancelFileOperation()) return;
        if (cancelling_) return;
        if (spec_.modal_owner) { CloseWindow(); return; }
        if (!spec_.begin_cancel || !spec_.begin_cancel() || !spec_.poll_submit) {
            if (!waiting_) CloseWindow();
            return;
        }
        cancelling_ = true;
        SetWaiting(true);
        Invalidate();
    }

    void SetWaiting(bool waiting) {
        waiting_ = waiting;
        for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (edit) SendMessageW(edit, EM_SETREADONLY, waiting, 0);
    }

    std::wstring EntryPath(int row) const {
        const auto& entry = EntryAt(row);
        if (!entry.full_path.empty()) return path::FriendlyPathText(entry.full_path);
        if (directory_.empty()) return entry.name;
        return PathInDirectory(entry.name);
    }

    std::wstring PathInDirectory(const std::wstring& name) const {
        return directory_ + (directory_.ends_with(L'\\') ? L"" : L"\\") + name;
    }

    void UpdateClipboard() {
        clipboard_files_ = IsClipboardFormatAvailable(CF_HDROP) || ops::ClipboardHasShellFiles();
        Invalidate();
    }

    PickerCommandState CommandState() const {
        return {!done_ && loaded_ && !request_ && !folder_change_ && !waiting_ && !file_operation_,
            file_view_.is_file_system, selection_.size(), clipboard_files_, operations_ && operations_->Manager().CanUndo()};
    }

    void BeginFileOperation(ops::PickerFileRequest request, std::wstring reveal = {}) {
        if (!operations_) operations_ = ops::CreatePickerFileOperations();
        auto operation = std::make_shared<ops::PickerFileOperation>();
        const auto* file_request = std::get_if<ops::OpRequest>(&request);
        const bool renamed = file_request && file_request->type == ops::OpType::Rename;
        if (ops::SubmitPickerFileOperation(operations_, operation, std::move(request), window_, spec_.verify_copies)) {
            file_operation_ = std::move(operation);
            operation_reveal_ = std::move(reveal);
            operation_rename_ = renamed;
            notice_.clear();
            for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (edit) SendMessageW(edit, EM_SETREADONLY, TRUE, 0);
        } else notice_ = Get(StringId::OpFailed);
        Invalidate();
    }

    void ApplyFileOperation() {
        if (!file_operation_ || !file_operation_->ready.load(std::memory_order_acquire)) return;
        const auto operation = std::move(file_operation_);
        const auto result = operation->result;
        for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (edit) SendMessageW(edit, EM_SETREADONLY, FALSE, 0);
        if (std::exchange(cancel_after_operation_, false)) { CancelPicker(); return; }
        const bool renamed = SUCCEEDED(result) && operation_rename_ && !selection_.empty();
        if (renamed && !operation->renamed_path.empty()) {
            const auto slash = operation->renamed_path.find_last_of(L"\\/");
            operation_reveal_ = operation->renamed_path.substr(slash + 1);
        }
        if (renamed && filename_from_selection_ && !SourceEntry(*selection_.begin()).is_dir)
            SetFilename(operation_reveal_, true);
        if (renamed && basket_enabled_ && basket_sources_.contains(*selection_.begin())) {
            basket_.Remove(EntryPath(file_view_.ViewIndex(*selection_.begin())));
            basket_.Add(PathInDirectory(operation_reveal_));
            LayoutNameField();
        }
        if (operation->refresh)
            StartLoad(directory_, PickerNavigation::Navigate, SUCCEEDED(result) ? std::move(operation_reveal_) : std::wstring{}, renamed);
        operation_reveal_.clear();
        if (FAILED(result) && result != HRESULT_FROM_WIN32(ERROR_CANCELLED))
            notice_ = Get(StringId::OpFailed) + l10n::Pick(L"。", L". ") + format::FileOperationErrorText(result);
        UpdateClipboard();
    }

    void RunCommand(PickerCommand command) {
        using enum PickerCommand;
        if (!PickerCommandEnabled(command, CommandState())) return;
        if (command == Refresh) { Invoke(RefreshLocation); return; }
        if (command == Undo) { BeginFileOperation(ops::PickerUndo{}); return; }
        if (command == Rename) { BeginRename(); return; }
        if (command == Open) { ActivateRow(file_view_.ViewIndex(*selection_.begin())); return; }
        if (command == New) {
            if (!menu_.Create(window_, &compositor_, scale_)) return;
            menu_.SetTheme(dark_, accent_);
            const auto bounds = Bounds(ToolbarFirst);
            POINT start{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top)};
            POINT end{static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
            ClientToScreen(window_, &start);
            ClientToScreen(window_, &end);
            const int choice = menu_.TrackDropdown({start.x, start.y, end.x, end.y}, PickerNewMenu());
            if (choice) RunCommand(static_cast<PickerCommand>(choice));
            return;
        }
        if (command == Paste) {
            BeginFileOperation(ops::PickerClipboardPaste{directory_, GetClipboardSequenceNumber()});
            return;
        }
        std::vector<std::wstring> paths;
        ops::OpRequest request;
        if (command != NewFile && command != NewFolder && command != NewText) {
            for (const int row : SelectedRows()) {
                paths.push_back(EntryPath(row));
                if (command == Recycle) request.delete_identities.push_back(EntryAt(row).identity);
            }
        }
        if (command == Cut || command == Copy || command == CopyPath) {
            BeginFileOperation(ops::PickerClipboardWrite{std::move(paths), command == Cut, command == CopyPath});
            return;
        }
        if (command == Properties) {
            BeginFileOperation(ops::PickerProperties{std::move(paths)});
            return;
        }
        if (command == Recycle) {
            request.type = ops::OpType::RecycleDelete;
            request.sources = std::move(paths);
            BeginFileOperation(std::move(request));
            return;
        }
        const auto directory = directory_;
        auto name = PromptPickerName(window_, command, dark_, accent_);
        if (name.empty() || !CommandState().ready || directory_ != directory) return;
        if (command == NewText && name.find(L'.') == std::wstring::npos) name += L".txt";
        request.type = command == NewFolder ? ops::OpType::CreateFolder : ops::OpType::CreateTextFile;
        request.sources.push_back(PathInDirectory(name));
        BeginFileOperation(std::move(request), std::move(name));
    }

    void BeginRename() {
        rename_click_due_ = 0;
        if (file_view_.rename_index >= 0) return;
        const int source = *selection_.begin();
        const int row = file_view_.ViewIndex(source);
        if (row < 0) return;
        file_surface_.Reset();
        if (!rename_edit_) {
            rename_edit_ = CreateEdit(RenameName, L"");
            if (!rename_edit_) return;
            SendMessageW(rename_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_), FALSE);
            SendMessageW(rename_edit_, EM_SETLIMITTEXT, 255, 0);
        }
        cursor_ = row;
        focus_ = Files;
        RevealCursor(false);
        const auto& entry = EntryAt(row);
        SetWindowTextW(rename_edit_, entry.name.c_str());
        file_view_.rename_index = source;
        LayoutRename();
        if (file_view_.rename_index < 0) return;
        SetFocus(rename_edit_);
        const auto stem = entry.name.rfind(L'.');
        SendMessageW(rename_edit_, EM_SETSEL, 0,
            entry.is_dir || stem == 0 || stem == std::wstring::npos ? -1 : static_cast<LPARAM>(stem));
        Invalidate();
    }

    void FinishRename(bool commit) {
        const int source = std::exchange(file_view_.rename_index, -1);
        if (source < 0) return;
        auto name = commit ? EditValue(rename_edit_) : std::wstring{};
        ShowWindow(rename_edit_, SW_HIDE);
        const int row = file_view_.ViewIndex(source);
        if (!name.empty() && row >= 0 && CommandState().ready && name != EntryAt(row).name) {
            ops::OpRequest request;
            request.type = ops::OpType::Rename;
            request.sources.push_back(EntryPath(row));
            request.new_name = name;
            BeginFileOperation(std::move(request), std::move(name));
        }
        Invalidate();
    }

    void LayoutRename() {
        if (file_view_.rename_index < 0) return;
        file_view_.scroll_x = HorizontalList() ? offset_ : 0.0f;
        file_view_.scroll_y = HorizontalList() ? 0.0f : offset_;
        auto field = file_renderer_.RenameFieldRect(file_view_, rows_, file_view_.rename_index);
        field.top = std::max(field.top, rows_.top);
        field.bottom = std::min(field.bottom, rows_.bottom);
        if (field.bottom - field.top < Px(16.0f) || field.right - field.left < Px(24.0f)) {
            FinishRename(false);
            return;
        }
        LayoutEdit(rename_edit_, field, 5.0f);
    }

    void ShowFileMenu(POINT point) {
        rename_click_due_ = 0;
        if (!CommandState().ready) return;
        ClearFileTooltip();
        Invalidate();
        bool item_menu = false;
        if (point.x == -1 && point.y == -1) {
            if (focus_ != Files && ToolbarCommand(focus_) == PickerCommand::None) return;
            item_menu = !selection_.empty();
            const auto item = item_menu && cursor_ >= 0 ? FileLayout(offset_).ItemRect(cursor_) : rows_;
            point = {static_cast<LONG>(item.left + Px(12)), static_cast<LONG>(
                std::clamp(item.top + Px(12), rows_.top, rows_.bottom))};
            ClientToScreen(window_, &point);
        } else {
            POINT client = point;
            ScreenToClient(window_, &client);
            const auto x = static_cast<float>(client.x), y = static_cast<float>(client.y);
            if (!ContainsRect(Bounds(Files), x, y)) return;
            const auto header = HitHeader(x, y);
            if (header.region == HitTestResult::ColumnHeader || header.region == HitTestResult::ColumnDivider) {
                if (!menu_.Create(window_, &compositor_, scale_)) return;
                menu_.SetTheme(dark_, accent_);
                const auto generation = file_view_.view_generation;
                auto columns = TrackDetailsColumnMenu(menu_, point, file_view_.details_columns, file_view_.ShowStatusColumn());
                if (!columns || done_ || generation != file_view_.view_generation) return;
                FileColumnWidths().ApplyLayout(std::move(*columns));
                RememberColumns();
                Invalidate();
                return;
            }
            const auto file = HitFile(x, y);
            if (file.scrollbar) return;
            const int row = file_view_.ViewIndex(file.source);
            item_menu = row >= 0;
            if (item_menu && !selection_.contains(file_view_.SourceIndex(row))) {
                const bool has_draft = spec_.mode == PickerMode::Save &&
                    !filename_from_selection_ && !EditValue(filename_).empty();
                Select(row, false, false, !has_draft);
            }
            focus_ = Files;
            SetFocus(window_);
        }
        auto state = CommandState();
        if (!item_menu) state.selected = 0;
        if (!menu_.Create(window_, &compositor_, scale_)) return;
        menu_.SetTheme(dark_, accent_);
        const int choice = menu_.TrackPopup(point, PickerContextMenu(state));
        if (choice) RunCommand(static_cast<PickerCommand>(choice));
    }

    void Submit() {
        if (!CanPick(basket_enabled_) || folder_change_) return;
        FilePickerResult candidate;
        candidate.filter_index = filter_index_;
        const auto draft = EditValue(filename_);
        if (!has_name_) {
            if (!context_selection_ && !selection_.empty()) {
                for (const int row : SelectedRows()) candidate.paths.push_back(EntryPath(row));
            } else if (file_view_.is_file_system) {
                candidate.paths.push_back(directory_);
            }
        } else if (!spec_.select_files_and_folders && !context_selection_ && selection_.size() == 1 && SourceEntry(*selection_.begin()).is_dir &&
                   (!basket_enabled_ || (basket_.Paths().empty() && Trim(draft).empty()))) {
            StartLoad(EntryPath(file_view_.ViewIndex(*selection_.begin())), PickerNavigation::IntoFolder);
            return;
        } else if (filename_from_selection_) {
            for (const int row : SelectedRows()) {
                if (spec_.select_files_and_folders || !EntryAt(row).is_dir) candidate.paths.push_back(EntryPath(row));
            }
        } else {
            std::vector<std::wstring> names;
            auto picked = basket_;
            if (basket_enabled_ && Trim(draft).empty()) candidate.paths = picked.Paths();
            else if (ParseNames(draft, CanSelectMultiple(), names)) {
                if (!fs::IsVirtualPath(directory_) && names.size() == 1 && names.front().find_first_of(L"\\/:") == std::wstring::npos) {
                    const auto matches = [&](const fs::DirEntry& entry) {
                        return entry.is_dir && _wcsicmp(entry.name.c_str(), names.front().c_str()) == 0;
                    };
                    std::wstring folder;
                    if (basket_enabled_ && file_view_.snapshot) {
                        const auto entry = std::ranges::find_if(*file_view_.snapshot, matches);
                        if (entry != file_view_.snapshot->end())
                            folder = directory_.empty() ? entry->name : PathInDirectory(entry->name);
                    } else if (const int row = FindRow(matches); row >= 0) folder = EntryPath(row);
                    if (!folder.empty()) {
                        SetFilename({}, false);
                        filename_query_.clear();
                        StartLoad(std::move(folder), PickerNavigation::IntoFolder);
                        return;
                    }
                }
                bool valid = true;
                for (const auto& name : names) {
                    auto path = ResolvePath(fs::IsVirtualPath(directory_) ? std::wstring_view{} : std::wstring_view(directory_), name);
                    if (path.empty()) { valid = false; break; }
                    if (!basket_enabled_) candidate.paths.push_back(std::move(path));
                    else if (!picked.Add(std::move(path))) {
                        notice_ = Get(StringId::PickerSelectionTooLarge);
                        Invalidate();
                        return;
                    }
                }
                if (!valid) candidate.paths.clear();
                else if (basket_enabled_) candidate.paths = picked.Paths();
            }
        }
        if (candidate.paths.empty()) {
            notice_ = Get(has_name_ ? StringId::PickerNoSelection : StringId::DirectoryUnavailable);
            Invalidate();
            return;
        }
        PublishSnapshot();
        if (spec_.begin_submit && !spec_.begin_submit(candidate)) {
            notice_ = Get(StringId::PickerSubmitFailed);
            Invalidate();
            return;
        }
        result_ = std::move(candidate);
        if (!spec_.begin_submit || !spec_.poll_submit) { CloseWindow(true); return; }
        cancelling_ = false;
        SetWaiting(true);
        notice_.clear();
        Invalidate();
    }

    void SetFilename(const std::wstring& value, bool from_selection) {
        if (!filename_) return;
        updating_filename_ = true;
        SetWindowTextW(filename_, value.c_str());
        updating_filename_ = false;
        filename_from_selection_ = from_selection;
        QueueSnapshot();
    }

    void RestoreBasketRows() {
        basket_sources_.clear();
        if (basket_.Paths().empty()) return;
        const bool recent = directory_ == model::MakeRecentPath();
        std::set<std::wstring_view, PickerPathLess> names;
        const std::wstring prefix = directory_.ends_with(L'\\') ? directory_ : directory_ + L'\\';
        for (std::wstring_view path : basket_.Paths()) {
            if (recent) names.insert(path);
            else if (path.size() > prefix.size() && pulse::path::EqualInsensitive(path.substr(0, prefix.size()), prefix) &&
                path.find(L'\\', prefix.size()) == path.npos) names.insert(path.substr(prefix.size()));
        }
        if (names.empty()) return;
        const bool highlight = !context_selection_ &&
            (selection_.empty() || !SourceEntry(*selection_.begin()).is_dir);
        for (int row = 0; row < static_cast<int>(Size()); ++row) {
            const auto& entry = EntryAt(row);
            if (entry.is_dir || (recent ? !names.contains(EntryPath(row)) : !names.contains(entry.name))) continue;
            const int source = file_view_.SourceIndex(row);
            basket_sources_.insert(source);
            if (highlight) {
                selection_.insert(source);
                if (cursor_ < 0) cursor_ = anchor_ = row;
            }
        }
    }

    void UpdateBasketSelection() {
        for (const int source : basket_sources_) {
            if (!selection_.contains(source)) basket_.Remove(EntryPath(file_view_.ViewIndex(source)));
        }
        basket_sources_.clear();
        bool fits = true;
        for (const auto row : SelectedRows()) {
            const int source = file_view_.SourceIndex(row);
            if (basket_.Add(EntryPath(row))) basket_sources_.insert(source);
            else { selection_.erase(source); fits = false; }
        }
        SetFilename({}, false);
        if (!filename_query_.empty()) {
            filename_query_.clear();
            RefreshProjection();
        }
        notice_ = fits ? std::wstring{} : Get(StringId::PickerSelectionTooLarge);
        LayoutNameField();
    }

    void RemoveFromBasket(std::wstring_view path) {
        for (auto source = basket_sources_.begin(); source != basket_sources_.end(); ++source) {
            if (!pulse::path::EqualInsensitive(EntryPath(file_view_.ViewIndex(*source)), path)) continue;
            selection_.erase(*source);
            basket_sources_.erase(source);
            break;
        }
        basket_.Remove(path);
        BasketChanged();
    }

    void BasketChanged() {
        if (focus_ == BasketMenu && basket_.Paths().empty()) {
            focus_ = Name;
            SetFocus(filename_);
        }
        notice_.clear();
        LayoutNameField();
        QueueSnapshot();
        Invalidate();
    }

    void ShowBasketMenu() {
        if (!Enabled(BasketMenu) || !menu_.Create(window_, &compositor_, scale_)) return;
        menu_.SetTheme(dark_, accent_);
        const auto paths = basket_.Paths();
        std::vector<FluentMenuItem> items;
        items.reserve(paths.size() + 1);
        FluentMenuItem clear;
        clear.command = 1;
        clear.text = Get(StringId::ClearAll);
        clear.separator_after = true;
        items.push_back(std::move(clear));
        for (size_t i = 0; i < paths.size(); ++i) {
            FluentMenuItem remove;
            remove.command = static_cast<int>(i) + 2;
            remove.text = paths[i];
            remove.tooltip = paths[i];
            remove.glyph = L"\xE711";
            items.push_back(std::move(remove));
        }
        const auto rect = Bounds(BasketMenu);
        POINT start{static_cast<LONG>(rect.left), static_cast<LONG>(rect.top)};
        POINT end{static_cast<LONG>(rect.right), static_cast<LONG>(rect.bottom)};
        ClientToScreen(window_, &start);
        ClientToScreen(window_, &end);
        const int command = menu_.TrackDropdown({start.x, start.y, end.x, end.y}, std::move(items));
        if (done_ || !Enabled(BasketMenu) || command <= 0) return;
        if (command == 1) {
            for (int source : basket_sources_) selection_.erase(source);
            basket_sources_.clear();
            basket_.Clear();
            BasketChanged();
        } else if (static_cast<size_t>(command - 2) < paths.size()) {
            RemoveFromBasket(paths[static_cast<size_t>(command - 2)]);
        }
    }

    void Select(int row, bool shift, bool toggle, bool update_filename = true) {
        if (request_ || waiting_ || file_operation_ || row < 0 || static_cast<size_t>(row) >= Size()) return;
        cursor_ = row;
        const int source = file_view_.SourceIndex(row);
        if (basket_enabled_ && update_filename && !EntryAt(row).is_dir && (shift || toggle) &&
            (context_selection_ || (!selection_.empty() && SourceEntry(*selection_.begin()).is_dir)))
            selection_ = basket_sources_;
        context_selection_ = !update_filename;
        if (!CanSelectMultiple() || !IsMultiSelectEntry(EntryAt(row)) || (!shift && !toggle)) {
            selection_ = {source};
            anchor_ = row;
        } else if (shift) {
            if (anchor_ < 0 || !IsMultiSelectEntry(EntryAt(anchor_))) anchor_ = row;
            if (!toggle) selection_.clear();
            if (!selection_.empty() && !IsMultiSelectEntry(SourceEntry(*selection_.begin()))) selection_.clear();
            for (int i = std::min(anchor_, row); i <= std::max(anchor_, row); ++i) {
                if (IsMultiSelectEntry(EntryAt(i))) selection_.insert(file_view_.SourceIndex(i));
            }
        } else {
            if (!selection_.empty() && !IsMultiSelectEntry(SourceEntry(*selection_.begin())))
                selection_.clear();
            if (!selection_.erase(source)) selection_.insert(source);
            anchor_ = row;
        }
        if (update_filename) {
            if (!basket_enabled_) UpdateFilenameFromSelection();
            else if (!EntryAt(row).is_dir) UpdateBasketSelection();
        }
        QueueSnapshot();
        Invalidate();
    }

    void UpdateFilenameFromSelection() {
        if (!has_name_) return;
        if (selection_.empty() || (!spec_.select_files_and_folders && SourceEntry(*selection_.begin()).is_dir)) {
            if (spec_.mode == PickerMode::Open && filename_from_selection_) SetFilename({}, false);
            return;
        }
        std::wstring value;
        for (const int row : SelectedRows()) {
            const auto& name = EntryAt(row).name;
            if (selection_.size() == 1) { value = name; break; }
            if (value.size() + name.size() + 3 > 32767) break;
            if (!value.empty()) value += L' ';
            value += L'"' + name + L'"';
        }
        SetFilename(value, true);
    }

    void ActivateRow(int row) {
        if (request_ || waiting_ || file_operation_ || row < 0 || static_cast<size_t>(row) >= Size()) return;
        if (EntryAt(row).is_dir) StartLoad(EntryPath(row), PickerNavigation::IntoFolder);
        else { Select(row, false, false); Submit(); }
    }

    void AddressEnter() {
        const auto text = EditValue(address_);
        EndAddressEdit();
        auto value = Trim(text);
        if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
            value.remove_prefix(1);
            value.remove_suffix(1);
        }
        const auto computer = Get(StringId::ThisPc);
        if (Trim(value) == computer) { StartLoad({}); return; }
        if (Trim(value) == Get(StringId::Recent) && tree_.Catalog()) { StartLoad(model::MakeRecentPath()); return; }
        if (auto path = ResolvePath(fs::IsVirtualPath(AddressDirectory()) ? std::wstring_view{} : std::wstring_view(AddressDirectory()), value); !path.empty()) {
            StartLoad(std::move(path));
        } else {
            RestoreAddressText();
            notice_ = Get(StringId::DirectoryUnavailable);
            Invalidate();
        }
    }

    void ChooseFilter() {
        if (!Enabled(Filter) || !HasFilter() || !menu_.Create(window_, &compositor_, scale_)) return;
        menu_.SetTheme(dark_, accent_);
        std::vector<FluentMenuItem> items;
        for (size_t i = 0; i < spec_.filters.size(); ++i) {
            FluentMenuItem item;
            item.command = static_cast<int>(i + 1);
            item.text = spec_.filters[i].label;
            item.radio = i == filter_index_;
            item.radio_group = true;
            items.push_back(std::move(item));
        }
        const auto box = Bounds(Filter);
        POINT start{static_cast<LONG>(box.left), static_cast<LONG>(box.top)};
        POINT end{static_cast<LONG>(box.right), static_cast<LONG>(box.bottom)};
        ClientToScreen(window_, &start);
        ClientToScreen(window_, &end);
        const int choice = menu_.TrackDropdown({start.x, start.y, end.x, end.y}, std::move(items));
        if (done_ || choice <= 0 || filter_index_ == static_cast<size_t>(choice - 1)) return;
        filter_index_ = static_cast<size_t>(choice - 1);
        QueueSnapshot();
        RefreshProjection();
    }

    void NavigateTree(std::optional<FilePickerTree::Target> target) {
        if (!target || waiting_) return;
        if (target->native_folder) {
            if (spec_.on_open_native_folder) {
                spec_.on_open_native_folder(std::move(target->directory));
                CloseWindow();
            }
            return;
        }
        if (!target->pulse_folder) {
            StartLoad(std::move(target->directory));
            return;
        }
        auto path = spec_.current_pulse_directory();
        if (!path.empty()) StartLoad(std::move(path));
        else {
            notice_ = Get(StringId::DirectoryUnavailable);
            Invalidate();
        }
    }

    void ApplyTreeListing(UINT_PTR token = 0) {
        const bool had_catalog = static_cast<bool>(tree_.Catalog());
        if (tree_.ApplyListing(token, Animate())) {
            if (!had_catalog && tree_.Catalog() && !query_.empty()) RefreshProjection();
            ScheduleFrame();
            Invalidate();
        }
    }

    void ChooseView() {
        if (!Enabled(View) || !menu_.Create(window_, &compositor_, scale_)) return;
        menu_.SetTheme(dark_, accent_);
        constexpr int base = 1;
        const auto& bounds = Bounds(View);
        POINT start{static_cast<LONG>(bounds.left), static_cast<LONG>(bounds.top)};
        POINT end{static_cast<LONG>(bounds.right), static_cast<LONG>(bounds.bottom)};
        ClientToScreen(window_, &start);
        ClientToScreen(window_, &end);
        const auto choose_view = [&](int command) {
            const int index = command - base;
            if (done_ || index < 0 || index >= static_cast<int>(std::size(kFileViewChoices))) return false;
            const auto mode = ViewModeFromIndex(index);
            if (file_view_.view_mode == mode) return true;
            view_wheel_accum_ = 0;
            SetViewMode(mode, false);
            if (!menu_.ReplaceItems(BuildFileViewChoices(file_view_.view_mode, base)))
                menu_.RequestDismiss();
            return true;
        };
        menu_.TrackDropdown({start.x, start.y, end.x, end.y},
            BuildFileViewChoices(file_view_.view_mode, base), choose_view);
    }

    void ChooseOrder(Control control) {
        if (!Enabled(control) || !menu_.Create(window_, &compositor_, scale_)) return;
        menu_.SetTheme(dark_, accent_);
        constexpr int base = 1;
        auto items = control == Sort
            ? BuildFileSortChoices(order_.sort_column, order_.sort_direction, base, true, false, false,
                                   order_.secondary_sort)
            : BuildFileGroupingChoices(order_.group_mode, order_.group_direction, base, base + 5, base + 6);
        const auto& box = Bounds(control);
        POINT start{static_cast<LONG>(box.left), static_cast<LONG>(box.top)};
        POINT end{static_cast<LONG>(box.right), static_cast<LONG>(box.bottom)};
        ClientToScreen(window_, &start);
        ClientToScreen(window_, &end);
        const int item = menu_.TrackDropdown({start.x, start.y, end.x, end.y}, std::move(items)) - base;
        if (done_ || item < 0 || item > 6) return;
        if (control == Sort) {
            if (item < 4) {
                order_.sort_column = kFileSortColumns[item];
                order_.secondary_sort = {};
            } else order_.sort_direction = item == 5 ? SortDirection::Asc : SortDirection::Desc;
        } else {
            const auto previous = ActiveGrouping();
            if (item < 5) order_.group_mode = kFileGroupModes[item];
            else order_.group_direction = item == 5 ? SortDirection::Asc : SortDirection::Desc;
            if (previous == ActiveGrouping()) return;
        }
        RefreshProjection();
    }

    void ToggleQuery() {
        if (!query_edit_ || waiting_ || file_operation_) return;
        query_open_ = !query_open_;
        if (!query_open_) {
            focus_ = QueryToggle;
            SetFocus(window_);
            if (!query_.empty()) {
                query_.clear();
                RefreshProjection();
            }
        } else SetWindowTextW(query_edit_, L"");
        query_motion_.Tick(query_open_, AnimationTimeMs(), Animate(), kFilterRevealDurationMs);
        LayoutQuery(true);
        if (query_open_) SetFocus(query_edit_);
        ScheduleFrame();
        Invalidate();
    }

    void SetViewMode(ViewMode mode, bool direct) {
        if (mode == file_view_.view_mode) return;
        CancelColumnPress();
        ClearFileTooltip();
        const auto previous_grouping = ActiveGrouping();
        const auto previous = FileLayout(offset_).Metrics();
        const int first = previous.column_major
            ? static_cast<int>(offset_ / previous.cell_width) * previous.rows_per_column
            : static_cast<int>(offset_ / previous.cell_height) * previous.columns;
        scroll_.Reset();
        offset_ = 0.0f;
        file_view_.view_mode = mode;
        file_view_.view_mode_direct = direct;
        ++file_view_.view_mode_revision;
        Layout();
        const auto item = FileLayout(0).ItemRect(first);
        offset_ = std::clamp(HorizontalList() ? item.left - rows_.left : item.top - rows_.top, 0.0f, Maximum());
        pressed_row_ = last_clicked_row_ = -1;
        if (cursor_ >= 0) RevealCursor();
        if (previous_grouping != ActiveGrouping()) RefreshProjection();
        Invalidate();
    }

    void Invoke(Control id) {
        if (id == Close || id == Cancel) { CancelPicker(); return; }
        if (file_operation_) return;
        if (id == WindowsDialog) {
            if (!waiting_) {
                if (spec_.on_use_windows) spec_.on_use_windows();
                CloseWindow();
            }
            return;
        }
        if (waiting_) return;
        if (const auto command = ToolbarCommand(id); command != PickerCommand::None) {
            RunCommand(command);
            return;
        }
        switch (id) {
        case Back:
            if (Enabled(Back)) StartLoad(back_history_.back(), PickerNavigation::Back);
            break;
        case Forward:
            if (Enabled(Forward)) StartLoad(forward_history_.back(), PickerNavigation::Forward);
            break;
        case Up:
            if (Enabled(Up)) StartLoad(UpDirectory(directory_), PickerNavigation::Parent);
            break;
        case RefreshLocation:
            if (Enabled(RefreshLocation)) StartLoad(directory_);
            break;
        case Address: BeginAddressEdit(); break;
        case Primary: Submit(); break;
        case BasketMenu: ShowBasketMenu(); break;
        case CustomButton: if (ready_ && spec_.on_custom_button) spec_.on_custom_button(Snapshot()); break;
        case Filter: ChooseFilter(); break;
        case Sort:
        case Group: ChooseOrder(id); break;
        case QueryToggle: ToggleQuery(); break;
        case View: ChooseView(); break;
        default: break;
        }
    }

    bool Animate() const {
        return file_renderer_.MotionEnabled() && !snap_motion_ && !done_ &&
            IsWindowVisible(window_) && !IsIconic(window_);
    }

    void ScheduleFrame() {
        if (!Animate() || (!scroll_.Pending() && !tree_.Pending() && !interaction_pending_ &&
                !query_motion_.Pending() && !file_renderer_.SurfaceAnimating())) {
            frame_.Cancel(window_);
            KillTimer(window_, kFrameTimer);
        } else if (frame_.Request(window_)) {
            KillTimer(window_, kFrameTimer);
        } else if (!SetTimer(window_, kFrameTimer, 15, nullptr)) {
            const auto now = AnimationTimeMs();
            scroll_.Tick(offset_, Maximum(), now, false);
            tree_.Tick(now, false);
            snap_motion_ = true;
            TickQuery(now, false);
            Invalidate();
        }
    }

    bool TickQuery(uint64_t now, bool animate) {
        const float before = query_motion_.value;
        query_motion_.Tick(query_open_, now, animate, kFilterRevealDurationMs);
        if (before == query_motion_.value) return false;
        LayoutQuery(true);
        return true;
    }

    void TickFrame() {
        const auto now = AnimationTimeMs();
        const bool animate = Animate();
        const bool query_changed = TickQuery(now, animate);
        const bool list_changed = scroll_.Tick(offset_, Maximum(), now, animate);
        if (tree_.Tick(now, animate) || query_changed || list_changed || interaction_pending_ || file_renderer_.SurfaceAnimating())
            Invalidate();
        else ScheduleFrame();
    }

    void StopFrame() {
        CancelColumnPress();
        ClearHover();
        file_renderer_.ResetTooltip();
        scroll_.Reset();
        file_surface_.Reset();
        TickQuery(AnimationTimeMs(), false);
        tree_.Stop();
        last_clicked_row_ = -1;
        control_hover_ = {};
        file_scrollbar_hover_ = tooltip_hover_ = {};
        filename_focus_ = {};
        interaction_pending_ = false;
        snap_motion_ = false;
        frame_.Cancel(window_);
        KillTimer(window_, kFrameTimer);
    }

    void ScrollBy(float delta) {
        ClearFileTooltip();
        FinishRename(true);
        rename_click_due_ = 0;
        scroll_.ScrollBy(offset_, delta, Maximum(), ScrollExtent(), AnimationTimeMs(), Animate());
        ScheduleFrame();
        Invalidate();
    }

    void RevealCursor(bool animate = true) {
        animate = animate && Animate();
        const auto now = AnimationTimeMs();
        const float maximum = Maximum();
        scroll_.Tick(offset_, maximum, now, animate);
        scroll_.Reset();
        const auto item = FileLayout(offset_).ItemRect(cursor_);
        const bool horizontal = HorizontalList();
        const float start = horizontal ? item.left - rows_.left : item.top - rows_.top;
        const float end = horizontal ? item.right - rows_.right : item.bottom - rows_.bottom;
        const float extent = ScrollExtent();
        const float length = horizontal ? item.right - item.left : item.bottom - item.top;
        const float delta = start < 0.0f || length > extent ? start : std::max(0.0f, end);
        scroll_.ScrollBy(offset_, delta, maximum, extent, now, animate && std::abs(delta) <= extent);
        ScheduleFrame();
        Invalidate();
    }

    void ListKey(WPARAM key) {
        rename_click_due_ = 0;
        if (request_ || waiting_ || file_operation_) return;
        if (key == VK_RETURN) {
            if (cursor_ >= 0 && ((EntryAt(cursor_).is_dir && (has_name_ || selection_.size() <= 1)) ||
                (basket_enabled_ && !filename_query_.empty()))) ActivateRow(cursor_);
            else Submit();
            return;
        }
        if (key == VK_BACK) { Invoke(Up); return; }
        if (!Size()) return;
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        if (key == 'A' && ctrl && CanSelectMultiple()) {
            selection_.clear();
            context_selection_ = false;
            int first_selectable = -1;
            for (int row = 0; row < static_cast<int>(Size()); ++row) {
                if (!IsMultiSelectEntry(EntryAt(row))) continue;
                if (first_selectable < 0) first_selectable = row;
                selection_.insert(file_view_.SourceIndex(row));
            }
            if (first_selectable >= 0 && !selection_.contains(file_view_.SourceIndex(cursor_))) {
                cursor_ = anchor_ = first_selectable;
                RevealCursor();
            }
            if (basket_enabled_) UpdateBasketSelection();
            else UpdateFilenameFromSelection();
            QueueSnapshot();
            Invalidate();
            return;
        }
        if (key == VK_SPACE) { Select(cursor_, false, ctrl); return; }
        const auto layout = FileLayout(offset_);
        if ((key == VK_LEFT || key == VK_RIGHT) && layout.Metrics().columns <= 1) return;
        const int next = layout.IndexForKey(cursor_, key);
        if (next < 0) return;
        if (ctrl && CanSelectMultiple() && !shift) cursor_ = next;
        else Select(next, shift, ctrl && shift);
        RevealCursor();
        Invalidate();
    }

    void SearchPrefix(wchar_t ch) {
        if (request_ || waiting_ || !Size() || ch <= L' ' || GetKeyState(VK_CONTROL) < 0) return;
        const auto now = AnimationTimeMs();
        if (now - prefix_time_ > 850) prefix_.clear();
        prefix_time_ = now;
        if (prefix_.size() != 1 || prefix_.front() != ch) prefix_ += ch;
        const auto size = static_cast<int>(Size());
        const int start = std::max(0, cursor_ + (prefix_.size() == 1 ? 1 : 0));
        for (int i = 0; i < size; ++i) {
            const int row = (start + i) % size;
            const auto& name = EntryAt(row).name;
            const auto count = static_cast<int>(prefix_.size());
            if (name.size() >= prefix_.size() &&
                CompareStringOrdinal(name.data(), count, prefix_.data(), count, TRUE) == CSTR_EQUAL) {
                Select(row, false, false);
                RevealCursor();
                break;
            }
        }
    }

    float LayoutFooter(float width, float height) {
        using namespace dialog_style;
        const float margin = Px(kMargin), gap = Px(kGap), control = Px(kControlHeight);
        const float bottom = height - Px(16.0f);
        LayoutDialogActions(painter_, scale_, width, bottom, primary_label_, cancel_label_,
            controls_[Primary], controls_[Cancel]);
        float footer = height - Px(kFooterHeight);
        wrap_custom_button_ = false;
        if (spec_.modal_owner) return footer;

        const auto& custom = spec_.custom_button_label;
        const float fallback_width = painter_.MeasureButtonWidth(windows_label_);
        const float custom_width = custom.empty() ? 0.0f : painter_.MeasureButtonWidth(custom);
        const float custom_gap = custom.empty() ? 0.0f : gap;
        const float desired_width = fallback_width + custom_gap + custom_width;
        float available = std::max(0.0f, Bounds(Cancel).left - gap - margin);
        float row_bottom = bottom;
        float row_height = control;
        const float extra = height - Px(kMinimumHeight);
        const float minimum_width = control + custom_gap + (custom.empty() ? 0.0f : control);
        const bool second_row = desired_width > available &&
            (extra >= control + gap || available < minimum_width);
        if (second_row) {
            available = std::max(0.0f, width - 2 * margin);
            row_bottom -= control + gap;
        }
        const float usable = std::max(0.0f, available - custom_gap);
        const float fallback = std::min(fallback_width, custom.empty() ? usable :
            std::max(usable * 0.5f, usable - control));
        const float custom_left = margin + fallback + custom_gap;
        const float custom_space = std::min(custom_width, usable - fallback);
        if (second_row && custom_space >= control) {
            const float wrapped = painter_.MeasureWrappedButtonHeight(custom, custom_space);
            if (wrapped <= std::max(control, extra - gap)) {
                row_height = wrapped;
                wrap_custom_button_ = wrapped > control;
            }
        }
        controls_[WindowsDialog] = D2D1::RectF(margin, row_bottom - control, margin + fallback, row_bottom);
        controls_[CustomButton] = D2D1::RectF(custom_left, row_bottom - row_height,
            custom_left + custom_space, row_bottom);
        if (second_row) footer -= row_height + gap;
        return footer;
    }

    void Layout() {
        if (!compositor_.Dc() || done_) return;
        using namespace dialog_style;
        const float width = static_cast<float>(compositor_.Width());
        const float height = static_cast<float>(compositor_.Height());
        const float margin = Px(kMargin), gap = Px(kGap), control = Px(kControlHeight);
        const float footer = footer_top_ = LayoutFooter(width, height);
        const float top = Px(kTitleHeight + 12.0f);
        controls_[Close] = DialogCloseRect(width, scale_);
        const auto navigation = LayoutNavigationButtons(margin, top, scale_, width);
        std::copy(navigation.begin(), navigation.end(), controls_.begin() + Back);
        controls_[Address] = D2D1::RectF(navigation.back().right + Px(10), top, width - margin, top + control);
        const float list_top = top + control + Px(12.0f);
        const float name_top = footer - Px(44.0f);
        const float list_bottom = (has_name_ ? name_top : footer) - Px(28.0f);
        const float sidebar_width = Px(width / scale_ < 660.0f ? 176.0f : 244.0f);
        const float list_left = margin + sidebar_width + gap;
        controls_[Locations] = D2D1::RectF(margin, list_top, margin + sidebar_width, list_bottom);
        tree_.Layout(Bounds(Locations), scale_, Animate());
        controls_[View] = D2D1::RectF(width - margin - control, list_top, width - margin, list_top + control);
        float tool_right = Bounds(View).left;
        float full_tools_width = 0.0f;
        for (const auto id : {Sort, Group, QueryToggle})
            full_tools_width += painter_.MeasureButtonWidth(Get(ViewToolLabel(id)), ViewToolGlyph(id), id != QueryToggle);
        show_order_labels_ = tool_right - list_left >= full_tools_width + control * static_cast<float>(kPickerToolbar.size());
        for (const auto id : {QueryToggle, Group, Sort}) {
            const float button = show_order_labels_
                ? painter_.MeasureButtonWidth(Get(ViewToolLabel(id)), ViewToolGlyph(id), id != QueryToggle) : control;
            controls_[id] = D2D1::RectF(tool_right - button, list_top, tool_right, list_top + control);
            tool_right -= button;
        }
        const float toolbar_width = std::max(0.0f, tool_right - list_left);
        const float icon_width = std::min(control, toolbar_width / static_cast<float>(kPickerToolbar.size()));
        const auto new_button = PickerCommandPresentation(PickerCommand::New);
        const float full_new_width = painter_.MeasureButtonWidth(Get(new_button.label), new_button.glyph, true);
        const float new_width = std::min(full_new_width, toolbar_width - icon_width * (ToolbarLast - ToolbarFirst));
        show_new_label_ = new_width + 0.5f >= full_new_width;
        float x = list_left;
        for (int i = ToolbarFirst; i <= ToolbarLast; ++i) {
            const float button_width = i == ToolbarFirst ? new_width : icon_width;
            controls_[i] = D2D1::RectF(x, list_top, x + button_width, list_top + control);
            x += button_width;
        }
        const float files_top = list_top + control + gap;
        query_slot_ = D2D1::RectF(list_left, files_top, width - margin, files_top + control);
        controls_[Files] = D2D1::RectF(list_left, files_top, width - margin, list_bottom);
        notice_rect_ = D2D1::RectF(list_left, list_bottom + Px(1.0f), width - margin,
            (has_name_ ? name_top : footer) - Px(1.0f));
        if (has_name_) {
            const float filter_width = Px(width / scale_ < 550.0f ? 146.0f : 198.0f);
            const float name_end = width - margin - (HasFilter() ? filter_width + gap : 0.0f);
            const float label_width = std::min(painter_.MeasureButtonWidth(name_label_) - Px(8.0f),
                std::max(Px(32.0f), name_end - margin - Px(112.0f)));
            name_label_rect_ = D2D1::RectF(margin, name_top, margin + label_width, name_top + control);
            if (HasFilter()) controls_[Filter] = D2D1::RectF(width - margin - filter_width,
                name_top, width - margin, name_top + control);
            controls_[Name] = D2D1::RectF(name_label_rect_.right, name_top, name_end, name_top + control);
        }
        if (!query_motion_.initialized) query_motion_.Tick(query_open_, AnimationTimeMs(), false, kFilterRevealDurationMs);
        LayoutQuery(false);
        scroll_.Tick(offset_, Maximum(), AnimationTimeMs(), Animate());
        if (pointer_) UpdateHover(pointer_->x, pointer_->y);
        ScheduleFrame();
        LayoutAddress();
        LayoutNameField();
        LayoutRename();
    }

    void LayoutQuery(bool preserve_anchor) {
        using namespace dialog_style;
        const auto previous = FileLayout(offset_);
        const float progress = query_motion_.value;
        const float control = Px(kControlHeight);
        const float reveal = std::round(control * progress);
        query_frame_ = query_slot_;
        query_frame_.top += reveal - control;
        query_frame_.bottom += reveal - control;
        controls_[Query] = D2D1::RectF(query_slot_.left, query_slot_.top, query_slot_.right, query_frame_.bottom);
        controls_[Files].top = query_slot_.top + std::round(Px(kControlHeight + kGap) * progress);
        rows_ = file_renderer_.FileRowsRect(FileFrame(), file_view_.view_mode);

        if (preserve_anchor) {
            const auto next = FileLayout(offset_);
            float shift = 0.0f;
            if (HorizontalList() && previous.Metrics().rows_per_column != next.Metrics().rows_per_column) {
                const int first = previous.VisibleRange().first;
                if (first >= 0) shift = next.ItemRect(first).left - previous.ItemRect(first).left;
            }
            scroll_.Rebase(offset_, shift, Maximum());
            if (pointer_) UpdateHover(pointer_->x, pointer_->y);
            LayoutRename();
        }

        if (!query_edit_) return;
        if (query_open_ || progress > 0.0f) {
            const float line = static_cast<float>(EditLineHeight(query_edit_, font_, Pixels(kControlHeight)));
            const float hidden_height = (control + line) * 0.5f;
            // Keep the native line inside the exposed field before fading it in.
            const float opacity = progress == 1.0f ? 1.0f :
                std::clamp((reveal - hidden_height) / std::max(1.0f, control - hidden_height), 0.0f, 1.0f);
            if (opacity != query_opacity_) compositor_.SetEditOpacity(query_edit_, opacity);
            query_opacity_ = opacity;
            LayoutEdit(query_edit_, query_frame_, 8.0f, !preserve_anchor || !IsWindowVisible(query_edit_));
        } else {
            query_opacity_ = 0.0f;
            compositor_.SetEditOpacity(query_edit_, 0.0f);
            ShowWindow(query_edit_, SW_HIDE);
            if (GetWindowTextLengthW(query_edit_)) SetWindowTextW(query_edit_, L"");
        }
    }

    void LayoutNameField() {
        auto edit = Bounds(Name);
        controls_[BasketMenu] = {};
        basket_chips_.clear();
        const auto& paths = basket_.Paths();
        if (!paths.empty()) {
            const float inset = Px(4);
            const float minimum_edit_width = std::min(Px(120), (edit.right - edit.left) * 0.4f);
            const float more_width = painter_.MeasureButtonWidth(L"+" + std::to_wstring(paths.size()));
            const float last = edit.right - minimum_edit_width - more_width - inset;
            float left = edit.left + inset;
            for (const auto& path : paths) {
                const float available = last - left;
                if (available < Px(68)) break;
                const float width = std::min(available, std::clamp(
                    painter_.MeasureButtonWidth(PickerPathLeaf(path)) + Px(16), Px(68), Px(164)));
                basket_chips_.push_back(D2D1::RectF(left, edit.top + inset, left + width, edit.bottom - inset));
                left += width + inset;
            }
            controls_[BasketMenu] = D2D1::RectF(left, edit.top + inset, left + more_width, edit.bottom - inset);
            edit.left = left + more_width;
        }
        LayoutEdit(filename_, edit);
        if (pointer_) UpdateHover(pointer_->x, pointer_->y);
    }

    D2D1_RECT_F BasketRemoveBounds(size_t i) const {
        auto bounds = basket_chips_[i];
        bounds.left = bounds.right - Px(24);
        return bounds;
    }

    int HitBasketChip(float x, float y) const {
        for (size_t i = 0; i < basket_chips_.size(); ++i)
            if (ContainsRect(basket_chips_[i], x, y)) return static_cast<int>(i);
        return -1;
    }

    int HitBasketRemove(float x, float y) const {
        const int chip = HitBasketChip(x, y);
        return chip >= 0 && ContainsRect(BasketRemoveBounds(static_cast<size_t>(chip)), x, y) ? chip : -1;
    }

    void DrawBasket(const Theme& theme, bool high_contrast) {
        const auto& paths = basket_.Paths();
        if (paths.empty()) return;
        const bool enabled = Enabled(BasketMenu);
        const float radius = Px(theme.radius_control);
        for (size_t i = 0; i < basket_chips_.size(); ++i) {
            const auto bounds = basket_chips_[i];
            const auto remove = BasketRemoveBounds(i);
            const auto color = enabled ? theme.text : theme.text_disabled;
            painter_.FillRoundedRect(bounds, radius, theme.fill_hover);
            painter_.StrokeRoundedRect(bounds, radius, theme.stroke_card);
            fluent::ControlState state{};
            state.enabled = enabled;
            state.hovered = pointer_ && ContainsRect(remove, pointer_->x, pointer_->y);
            state.pressed = state.hovered && pressed_basket_path_ == paths[i];
            painter_.DrawText(PickerPathLeaf(paths[i]),
                D2D1::RectF(bounds.left + Px(8), bounds.top, remove.left, bounds.bottom),
                compositor_.SmallFormat(), color);
            fluent::ButtonSpec close{remove, {}, {}, fluent::ButtonKind::Transparent, state, true};
            close.skip_glyph = true;
            painter_.DrawButton(close);
            painter_.DrawGlyph(L"\xE711", remove,
                high_contrast && state.hovered && enabled ? theme.text_selected : color, true, 12.0f);
        }
        const auto remaining = paths.size() - basket_chips_.size();
        auto state = State(BasketMenu);
        fluent::ButtonSpec more{Bounds(BasketMenu), {}, L"\xE712", fluent::ButtonKind::Transparent, state, true};
        const auto count = L"+" + std::to_wstring(remaining);
        if (remaining) {
            more.text = count;
            more.glyph = {};
            more.icon_only = false;
        }
        painter_.DrawButton(more);
    }

    void LayoutEdit(HWND edit, D2D1_RECT_F box, float padding = 8.0f, bool present = true) {
        if (!edit || box.right <= box.left) return;
        const int height = EditLineHeight(edit, font_, Pixels(dialog_style::kControlHeight));
        SetWindowPos(edit, HWND_TOP, static_cast<int>(std::lround(box.left + Px(padding))),
            static_cast<int>(std::lround((box.top + box.bottom - height) * 0.5f)),
            static_cast<int>(std::lround(box.right - box.left - Px(padding * 2.0f))), height,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (present) PresentChildEdit(compositor_, compositor_.TextFormat(), Foreground(), Background(), edit);
    }

    void RecreateFont() {
        HFONT next = typography::CreateEditFont(scale_);
        if (!next) return;
        for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (edit)
            SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        if (font_) DeleteObject(font_);
        font_ = next;
    }

    D2D1_COLOR_F Foreground() const { return ChildEditColor(ChildEditTextColor(dark_)); }
    D2D1_COLOR_F Background() const { return ChildEditColor(ChildEditBackColor(dark_)); }

    bool Enabled(Control id) const {
        if (waiting_) return !cancelling_ && (spec_.modal_owner || spec_.begin_cancel) && (id == Close || id == Cancel);
        if (file_operation_) return id == Close || id == Cancel;
        if (id == BasketMenu) return !basket_.Paths().empty();
        if (id == Query) return query_open_;
        if (const auto command = ToolbarCommand(id); command != PickerCommand::None)
            return PickerCommandEnabled(command, CommandState());
        if (id >= Back && id <= RefreshLocation) {
            if (!loaded_ || request_ || folder_change_) return false;
            return id == Back ? !back_history_.empty()
                : id == Forward ? !forward_history_.empty()
                : id == Up ? !directory_.empty() : true;
        }
        if (id == Primary) return CanPick(basket_enabled_) && !folder_change_;
        if (id == Filter) return loaded_ && !folder_change_ && !LoadingFiles();
        if (id == View) return !request_ || !request_->folder_view;
        if (id == Sort || id == Group) return loaded_ && !folder_change_ && !LoadingFiles() &&
            (id == Sort || !directory_.empty());
        return true;
    }

    float HoverOpacity(BinaryTransition& track, bool hovered) {
        track.TickHover(hovered, frame_now_, frame_animate_);
        interaction_pending_ |= track.Pending();
        return track.value;
    }

    fluent::ControlState State(Control id) {
        fluent::ControlState state{};
        state.enabled = Enabled(id);
        state.hovered = id == hover_;
        state.pressed = id == pressed_ && state.hovered;
        state.keyboard_focus = id == focus_ && GetFocus() == window_;
        state.hover_progress = HoverOpacity(control_hover_[id], state.enabled && state.hovered);
        return state;
    }

    D2D1_RECT_F FileFrame() const {
        const auto frame = Bounds(Files);
        return D2D1::RectF(frame.left + 1, frame.top + 1, frame.right - 1, frame.bottom - 1);
    }

    void ClearFileTooltip() {
        if (file_tooltip_due_) KillTimer(window_, kFileTooltipTimer);
        file_tooltip_due_ = 0;
        file_tooltip_source_ = -1;
        file_tooltip_.clear();
    }

    void DrawFileTooltip(const Theme& theme) {
        const bool eligible = file_view_.hover_index >= 0 && pressed_ == None && !menu_.IsOpen() &&
            CanPick() && !folder_change_ && file_view_.rename_index < 0 && !scroll_.Pending() &&
            !file_surface_.pending && !file_renderer_.EmbeddedFileItemsMoving();
        const int source = eligible ? file_view_.hover_index : -1;
        if (source != file_tooltip_source_) {
            ClearFileTooltip();
            if (source >= 0) {
                file_tooltip_source_ = source;
                file_tooltip_due_ = GetTickCount64() + kTooltipDelayMs;
                SetTimer(window_, kFileTooltipTimer, kTooltipDelayMs, nullptr);
            }
        }
        // The painted name and visible columns determine whether a hint is needed.
        if (file_tooltip_due_ && GetTickCount64() >= file_tooltip_due_) {
            KillTimer(window_, kFileTooltipTimer);
            file_tooltip_due_ = 0;
            file_tooltip_ = FileRowTooltip(file_renderer_, SourceEntry(source),
                {directory_, file_view_.view_mode, tree_.Catalog().get(), spec_.is_cloud_path});
        }
        // Long names can wrap beyond the list in a narrow dialog. Keep the
        // overlay between the native edits so no child window obscures it.
        const auto area = D2D1::RectF(0, query_opacity_ > 0.0f ? Bounds(Query).bottom : Bounds(Address).bottom,
            static_cast<float>(compositor_.Width()), has_name_ ? Bounds(Name).top : footer_top_);
        file_renderer_.DrawTooltip({file_tooltip_, pointer_.value_or(D2D1_POINT_2F{}), HitTestResult::Row, source},
            area, theme, frame_now_, frame_animate_);
    }

    void DrawRows(const Theme& theme, bool high_contrast) {
        const auto frame = Bounds(Files);
        const float radius = Px(theme.radius_control);
        const bool focused = focus_ == Files && (GetFocus() == window_ || (rename_edit_ && GetFocus() == rename_edit_));
        painter_.FillRoundedRect(frame, radius, theme.surface_card);
        painter_.StrokeRoundedRect(frame, radius, theme.stroke_card);
        file_view_.loading = LoadingFiles();
        file_view_.picker_animation_enabled = frame_animate_;
        if (file_view_.loading || !Size() || cursor_ < 0) DrawFileFocus(frame, radius, theme, focused, high_contrast);
        file_view_.scroll_x = HorizontalList() ? offset_ : 0.0f;
        file_view_.scroll_y = HorizontalList() ? 0.0f : offset_;
        file_view_.selected_count = static_cast<int>(selection_.size());
        const bool resizing = column_resize_.Active();
        const auto file = !waiting_ && !dragging_ && !resizing && pointer_
            ? HitFile(pointer_->x, pointer_->y) : FileHit{};
        file_view_.hover_index = file.source;
        int divider = column_resize_.divider;
        if (!resizing && pointer_ && pressed_ == None) {
            const auto hit = HitHeader(pointer_->x, pointer_->y);
            if (hit.region == HitTestResult::ColumnDivider) divider = hit.index;
        }
        const float scrollbar_hover = HoverOpacity(file_scrollbar_hover_, !file_view_.loading && !waiting_ &&
            !resizing && (dragging_ || file.scrollbar));
        file_renderer_.DrawEmbeddedFileView(file_view_, FileFrame(), theme, focused, scrollbar_hover, divider, resizing,
            file_surface_, navigation_target_ ? *navigation_target_ : directory_,
            frame_animate_ && file_view_.rename_index < 0, [&] {
                DrawRowFeedback(radius, theme, focused, high_contrast);
            });
    }

    void DrawRowFeedback(float radius, const Theme& theme, bool focused, bool high_contrast) {
        if (file_view_.loading || !Size()) {
            if (loaded_ && !file_view_.loading && Viewport() >= Px(100.0f)) {
                const auto viewport = filtered_ ? D2D1::SizeF(320.0f, 240.0f) : D2D1::SizeF(512.0f, 360.0f);
                const auto layout = MakePaneEmptyLayout(rows_, scale_, false, viewport.width / viewport.height, false);
                if (high_contrast || !painter_.DrawSvgResource(
                        filtered_ ? IDR_NO_FILTER_RESULTS_SVG : IDR_EMPTY_FOLDER_SVG, layout.art, nullptr,
                        viewport, dark_ ? 1.0f : 0.68f)) {
                    const float size = Px(36.0f);
                    const float x = (layout.art.left + layout.art.right - size) * 0.5f;
                    const float y = (layout.art.top + layout.art.bottom - size) * 0.5f;
                    painter_.DrawGlyph(filtered_ ? L"\xE721" : L"\xE8B7",
                        D2D1::RectF(x, y, x + size, y + size), theme.text_secondary);
                }
                painter_.DrawText(Get(filtered_ ? StringId::NoFilteredResults : StringId::FolderEmpty),
                    layout.title, compositor_.HeaderFormat(), theme.text, fluent::HorizontalAlignment::Center);
                return;
            }
            const auto message = file_view_.loading ? StringId::LoadingEllipsis :
                !loaded_ ? StringId::DirectoryUnavailable :
                filtered_ ? StringId::NoFilteredResults : StringId::FolderEmpty;
            painter_.DrawText(Get(message), D2D1::RectF(rows_.left + Px(14), rows_.top + Px(8),
                rows_.right - Px(14), rows_.top + Px(40)), compositor_.TextFormat(), theme.text_secondary);
            return;
        }
        if (cursor_ < 0 || !focused || (!high_contrast && !keyboard_file_focus_)) return;
        auto focus = file_renderer_.EmbeddedFileItemRect(file_view_, FileLayout(offset_), rows_, cursor_);
        focus.left += Px(4);
        focus.right -= Px(4);
        focus.top += Px(1);
        focus.bottom -= Px(1);
        auto* dc = compositor_.Dc();
        dc->PushAxisAlignedClip(rows_, D2D1_ANTIALIAS_MODE_ALIASED);
        DrawFileFocus(focus, radius, theme, focused, high_contrast);
        dc->PopAxisAlignedClip();
    }

    void DrawFileFocus(const D2D1_RECT_F& bounds, float radius, const Theme& theme,
                       bool focused, bool high_contrast) {
        if (!focused) return;
        if (high_contrast) painter_.DrawFocusRing(bounds, radius);
        else if (keyboard_file_focus_) painter_.FillRoundedRect(bounds, radius, theme.fill_hover);
    }

    bool Render() {
        if (compositor_.NeedsRecovery()) {
            file_surface_.Reset();
            if (!compositor_.Recover()) return false;
            compositor_.RecreateTextFormats(scale_);
            painter_.SetCompositor(&compositor_);
            file_renderer_.SetCompositor(&compositor_);
            Layout();
        }
        if (!compositor_.Dc()) return false;
        const bool high_contrast = IsHighContrast();
        const auto theme = high_contrast ? MakeHighContrastTheme() : MakeTheme(dark_, accent_);
        frame_now_ = AnimationTimeMs();
        frame_animate_ = Animate();
        interaction_pending_ = false;
        BeginSurface(compositor_, painter_, theme, dark_, high_contrast, backdrop_, scale_);
        auto close = State(Close);
        if (!high_contrast) {
            close.checked = close.keyboard_focus && keyboard_file_focus_;
            close.keyboard_focus = false;
        }
        DrawDialogHeader(compositor_, painter_, theme, scale_, title_,
            spec_.mode == PickerMode::Folder ? L"\xE8B7" : L"\xE8A5", close);
        DrawDialogFooter(compositor_, painter_, theme, footer_top_);
        for (int id = Back; id <= RefreshLocation; ++id) {
            const auto control = static_cast<Control>(id);
            toolbar_icons::DrawNavigationButton(painter_, Bounds(control), kNavigationGlyphs[id - Back],
                theme, State(control), high_contrast);
        }
        auto address = State(Address);
        address.focused = address_editing_ && GetFocus() == address_;
        painter_.DrawTextFieldFrame(Bounds(Address), address, address_editing_);
        if (!address_editing_) {
            const bool enabled = Enabled(Address);
            const int hover = pointer_ && enabled ? HitBreadcrumb(pointer_->x, pointer_->y) : -1;
            for (size_t i = 0; i < breadcrumbs_.size(); ++i) {
                const auto& crumb = breadcrumbs_[i];
                const bool hovered = static_cast<int>(i) == hover;
                const float opacity = HoverOpacity(breadcrumb_hover_[i], hovered);
                DrawBreadcrumbSegmentHighlight(painter_, theme, crumb, opacity, hovered && pressed_breadcrumb_ == crumb.path);
                DrawBreadcrumbSegmentLabel(painter_, compositor_, theme, crumb, i != 0,
                    !enabled ? theme.text_disabled : high_contrast && hovered ? theme.text_selected : theme.text);
            }
        }
        for (int i = ToolbarFirst; i <= ToolbarLast; ++i) {
            const auto id = static_cast<Control>(i);
            const auto info = PickerCommandPresentation(ToolbarCommand(id));
            const bool has_label = i == ToolbarFirst && show_new_label_;
            const auto label = has_label ? std::wstring_view(Get(info.label)) : std::wstring_view{};
            painter_.DrawButton({Bounds(id), label, info.glyph, fluent::ButtonKind::Transparent,
                State(id), !has_label, i == ToolbarFirst});
        }
        painter_.DrawButton({Bounds(View), {}, kFileViewChoices[ViewModeIndex(file_view_.view_mode)].glyph,
            fluent::ButtonKind::Transparent, State(View), true});
        for (const auto id : {Sort, Group, QueryToggle}) {
            auto state = State(id);
            state.checked = id == QueryToggle && query_open_;
            const auto label = show_order_labels_ ? std::wstring_view(Get(ViewToolLabel(id))) : std::wstring_view{};
            painter_.DrawButton({Bounds(id), label, ViewToolGlyph(id), fluent::ButtonKind::Transparent,
                state, !show_order_labels_, show_order_labels_ && id != QueryToggle});
        }
        if (query_opacity_ > 0.0f) {
            auto state = State(Query);
            state.enabled = !waiting_ && !file_operation_;
            state.focused = GetFocus() == query_edit_;
            auto* dc = compositor_.Dc();
            if (query_opacity_ < 1.0f) dc->PushLayer(D2D1::LayerParameters1(Bounds(Query), nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), query_opacity_), nullptr);
            painter_.DrawTextFieldFrame(query_frame_, state, true);
            if (query_opacity_ < 1.0f) dc->PopLayer();
        }
        interaction_pending_ |= tree_.Draw(compositor_, file_renderer_, painter_, theme, Enabled(Locations),
            focus_ == Locations && GetFocus() == window_ && (high_contrast || keyboard_file_focus_),
            high_contrast, pointer_, frame_now_, frame_animate_);
        DrawRows(theme, high_contrast);
        if (has_name_) {
            painter_.DrawText(name_label_, name_label_rect_, compositor_.TextFormat(), theme.text);
            auto name = State(Name);
            name.focused = GetFocus() == filename_;
            if (!filename_focus_.initialized) filename_focus_.Tick(name.focused, frame_now_, false, 0.0f);
            name.focus_progress = HoverOpacity(filename_focus_, name.focused);
            painter_.DrawTextFieldFrame(Bounds(Name), name, true);
            DrawBasket(theme, high_contrast);
            if (HasFilter()) painter_.DrawButton({Bounds(Filter), spec_.filters[filter_index_].label, {},
                fluent::ButtonKind::Standard, State(Filter), false, true});
        }
        const bool busy = waiting_ || file_operation_;
        if (busy || !notice_.empty() || !query_error_.empty()) painter_.DrawText(busy ?
            Get(cancel_after_operation_ ? StringId::OperationCenterCancelling : StringId::LoadingEllipsis) :
            (notice_.empty() ? query_error_ : notice_),
            notice_rect_, compositor_.SmallFormat(), busy ? theme.text_secondary : theme.danger);
        if (!spec_.modal_owner)
            painter_.DrawButton({Bounds(WindowsDialog), windows_label_, {}, fluent::ButtonKind::Standard, State(WindowsDialog)});
        if (!spec_.modal_owner && !spec_.custom_button_label.empty()) {
            fluent::ButtonSpec custom{Bounds(CustomButton), spec_.custom_button_label, {},
                fluent::ButtonKind::Standard, State(CustomButton)};
            custom.wrap_text = wrap_custom_button_;
            painter_.DrawButton(custom);
        }
        painter_.DrawButton({Bounds(Cancel), cancel_label_, {}, fluent::ButtonKind::Standard, State(Cancel)});
        painter_.DrawButton({Bounds(Primary), primary_label_, {}, fluent::ButtonKind::Primary, State(Primary)});
        DrawFileTooltip(theme);
        const bool show_tooltip = HasToolTip(hover_) &&
            pressed_ == None && !menu_.IsOpen() && GetTickCount64() - hover_started_ >= 500;
        if (show_tooltip) tooltip_control_ = hover_;
        const float tooltip_opacity = HoverOpacity(tooltip_hover_, show_tooltip);
        if (tooltip_opacity > 0.0f) {
            const auto info = ToolTipInfo(tooltip_control_);
            auto text = Get(info.label);
            if (*info.shortcut) text += L" (" + std::wstring(info.shortcut) + L")";
            const auto bounds = Bounds(tooltip_control_);
            const float right = static_cast<float>(compositor_.Width()) - Px(dialog_style::kMargin);
            const float width = std::min(painter_.MeasureButtonWidth(text), right - Bounds(Files).left);
            const float left = std::min(bounds.left, right - width);
            const auto tooltip = D2D1::RectF(left, bounds.bottom + Px(2), left + width, bounds.bottom + Px(30));
            auto* dc = compositor_.Dc();
            if (tooltip_opacity < 1.0f) dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), tooltip_opacity), nullptr);
            painter_.DrawTooltip(tooltip, text);
            if (tooltip_opacity < 1.0f) dc->PopLayer();
        }
        if (hovered_basket_chip_ >= 0 && tooltip_painted_ && !pressed_basket_path_ && !menu_.IsOpen()) {
            const size_t i = static_cast<size_t>(hovered_basket_chip_);
            const auto& path = basket_.Paths()[i];
            const auto bounds = basket_chips_[i];
            const float right = static_cast<float>(compositor_.Width()) - Px(dialog_style::kMargin);
            const float width = std::min(painter_.MeasureButtonWidth(path), right - Bounds(Name).left);
            const float left = std::min(bounds.left, right - width);
            painter_.DrawTooltip(D2D1::RectF(left, bounds.top - Px(30), left + width, bounds.top - Px(2)), path);
        }
        // Hand off once drawing succeeds, even if the picker is currently occluded.
        const bool frame_ready = EndSurface(compositor_);
        const bool snapped = snap_motion_;
        ScheduleFrame();
        if (snapped) snap_motion_ = false;
        return frame_ready;
    }

    static bool HasToolTip(Control id) {
        return (id >= Back && id <= RefreshLocation) || ToolbarCommand(id) != PickerCommand::None ||
            (id >= Sort && id <= View);
    }

    static PickerCommandInfo ToolTipInfo(Control id) {
        if (id >= Back && id <= RefreshLocation) {
            static constexpr PickerCommandInfo navigation[]{
                {StringId::Back, L"", L"Alt+Left"}, {StringId::Forward, L"", L"Alt+Right"},
                {StringId::Up, L"", L"Alt+Up"}, {StringId::Refresh, L"", L"F5"},
            };
            return navigation[id - Back];
        }
        return id >= Sort && id <= View ? PickerCommandInfo{ViewToolLabel(id), L""}
            : PickerCommandPresentation(ToolbarCommand(id));
    }

    void MoveFocus(bool backwards) {
        rename_click_due_ = 0;
        keyboard_file_focus_ = true;
        std::vector<DialogFocusTarget> targets;
        for (int i = Back; i < Count; ++i) {
            const auto id = static_cast<Control>(i);
            if (Enabled(id) && Bounds(id).right > Bounds(id).left)
                targets.push_back({id, id == Name ? filename_ : id == Query ? query_edit_ :
                    id == Address && address_editing_ ? address_ : nullptr});
        }
        targets.push_back({Close});
        MoveDialogFocus(window_, focus_, targets, backwards);
        if (focus_ == Address) BeginAddressEdit();
        if (focus_ == Files && cursor_ >= 0) RevealCursor();
        if (focus_ == Locations) {
            tree_.Focus(Animate());
            ScheduleFrame();
        }
        Invalidate();
    }

    bool Shortcut(WPARAM key, bool alt = false) {
        if (alt && (key == VK_LEFT || key == VK_RIGHT || key == VK_UP)) {
            Invoke(key == VK_LEFT ? Back : key == VK_RIGHT ? Forward : Up);
            return true;
        }
        if (GetFocus() == window_ && (focus_ == Files || ToolbarCommand(focus_) != PickerCommand::None)) {
            using enum PickerCommand;
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            const bool shift = GetKeyState(VK_SHIFT) < 0;
            auto command = PickerCommand::None;
            if (alt && key == VK_RETURN) command = Properties;
            if (!alt) {
                if (key == VK_APPS || (key == VK_F10 && shift)) { ShowFileMenu({-1, -1}); return true; }
                if (key == VK_F2) command = Rename;
                if (key == VK_DELETE && !shift) command = Recycle;
                if (ctrl && key == 'X' && !shift) command = Cut;
                if (ctrl && key == 'C') command = shift ? CopyPath : Copy;
                if (ctrl && key == 'V' && !shift) command = Paste;
                if ((!ctrl && !shift && key == VK_F7) || (ctrl && shift && key == 'N')) command = NewFolder;
            }
            if (command != PickerCommand::None) { RunCommand(command); return true; }
        }
        if (alt) return false;
        if (key == 'Z' && GetFocus() == window_ && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) >= 0) {
            RunCommand(PickerCommand::Undo);
            return true;
        }
        if (key == 'F' && GetKeyState(VK_CONTROL) < 0) {
            if (!query_open_) ToggleQuery();
            else SetFocus(query_edit_);
            return true;
        }
        if (key == VK_F4 || (key == 'L' && GetKeyState(VK_CONTROL) < 0)) {
            BeginAddressEdit();
            return true;
        }
        if (key == VK_F5) { Invoke(RefreshLocation); return true; }
        return false;
    }

    Control Hit(float x, float y) const {
        for (int i = Close; i < Count; ++i) {
            const auto id = static_cast<Control>(i);
            if (id == Query && (!query_open_ || query_opacity_ <= 0.0f)) continue;
            if (ContainsRect(Bounds(id), x, y)) return id;
        }
        return None;
    }

    HitTestResult HitHeader(float x, float y) const {
        HitTestResult hit;
        if (y < rows_.top && ContainsRect(FileFrame(), x, y) &&
            ShowsColumnHeader(file_view_.view_mode) && Enabled(Sort))
            file_renderer_.HitTestColumnHeader(file_view_, FileFrame(), x, hit);
        return hit;
    }

    void RememberColumns() {
        folder_columns_[directory_] = {file_view_.details_column_dividers, file_view_.details_columns};
    }

    MainRenderer::ColumnWidths FileColumnWidths() {
        return {file_view_.details_column_dividers, file_view_.search_column_dividers, file_view_.details_columns};
    }

    void CancelColumnPress() {
        if (!column_resize_.Active() && !pressed_column_) return;
        if (column_resize_.moved) RememberColumns();
        column_resize_ = {};
        pressed_column_.reset();
        pressed_ = None;
        if (GetCapture() == window_) ReleaseCapture();
    }

    void AutoFitColumn(int index) {
        file_renderer_.AutoFitColumn(FileFrame(), file_view_, index, FileColumnWidths());
        RememberColumns();
        Invalidate();
    }

    struct FileHit {
        int source = -1;
        bool scrollbar = false;
    };

    FileHit HitFile(float x, float y) const {
        if (request_ || !ContainsRect(rows_, x, y)) return {};
        const auto layout = FileLayout(offset_);
        D2D1_RECT_F track{}, thumb{};
        if (file_renderer_.FileScrollbarGeometry(layout, rows_, offset_, track, thumb) &&
            ContainsRect(track, x, y)) return {-1, true};
        const auto offset = file_surface_.IncomingOffset(directory_);
        if (!offset) return {};
        return {file_renderer_.FileItemFromPoint(file_view_, layout, rows_, x - *offset, y)};
    }

    int HitRow(float x, float y) const { return file_view_.ViewIndex(HitFile(x, y).source); }

    bool HitName(int row, float x, float y) const {
        const auto offset = file_surface_.IncomingOffset(directory_);
        if (!offset) return false;
        const auto layout = FileLayout(offset_);
        const auto final = layout.ItemRect(row);
        const auto current = file_renderer_.EmbeddedFileItemRect(file_view_, layout, rows_, row);
        return ContainsRect(layout.NameRect(row), x - *offset + final.left - current.left,
            y + final.top - current.top);
    }

    void DragScrollbar(float x, float y) {
        D2D1_RECT_F track{}, thumb{};
        if (!file_renderer_.FileScrollbarGeometry(FileLayout(0), rows_, offset_, track, thumb)) return;
        const bool horizontal = HorizontalList();
        const float position = horizontal ? x - track.left : y - track.top;
        const float length = horizontal ? thumb.right - thumb.left : thumb.bottom - thumb.top;
        const float travel = ScrollExtent() - length;
        if (travel > 0.0f) offset_ = Maximum() * std::clamp((position - drag_offset_) / travel, 0.0f, 1.0f);
        Invalidate();
    }

    void MouseDown(float x, float y) {
        ClearFileTooltip();
        rename_click_due_ = 0;
        pressed_rename_ = false;
        keyboard_file_focus_ = false;
        last_clicked_row_ = -1;
        clicked_filtered_basket_row_ = false;
        UpdateHover(x, y);
        const auto id = hover_;
        if (id == Address && Enabled(Address)) {
            const int crumb = HitBreadcrumb(x, y);
            if (crumb < 0) { BeginAddressEdit(); return; }
            pressed_breadcrumb_ = breadcrumbs_[static_cast<size_t>(crumb)].path;
        }
        if (id == Name || id == Query) {
            const int chip = id == Name ? HitBasketRemove(x, y) : -1;
            if (chip >= 0 && Enabled(BasketMenu)) {
                pressed_basket_path_ = basket_.Paths()[static_cast<size_t>(chip)];
                SetCapture(window_);
                Invalidate();
                return;
            }
            SetFocus(id == Query ? query_edit_ : filename_);
            return;
        }
        if (!Enabled(id) || id == None) return;
        focus_ = pressed_ = id;
        if (id == Files) {
            scroll_.Reset();
            ScheduleFrame();
        } else if (id == Locations) {
            tree_.MouseDown(x, y, IsHighContrast());
            ScheduleFrame();
        }
        pressed_row_ = HitRow(x, y);
        if (id == Files && pressed_row_ >= 0 && file_view_.rename_index < 0) {
            const int source = file_view_.SourceIndex(pressed_row_);
            pressed_rename_ = selection_.contains(source) && PickerCommandEnabled(PickerCommand::Rename, CommandState()) &&
                GetKeyState(VK_SHIFT) >= 0 && GetKeyState(VK_CONTROL) >= 0 &&
                HitName(pressed_row_, x, y);
        }
        SetFocus(window_);
        SetCapture(window_);
        if (id == Files) {
            const auto hit = HitHeader(x, y);
            if (hit.region == HitTestResult::ColumnDivider) {
                column_resize_ = file_renderer_.BeginColumnResize(FileFrame(), file_view_, hit.index, x);
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
            } else if (hit.region == HitTestResult::ColumnHeader) {
                pressed_column_ = hit.column;
            }
        }
        D2D1_RECT_F track{}, thumb{};
        if (id == Files && !request_ && file_renderer_.FileScrollbarGeometry(FileLayout(0), rows_, offset_, track, thumb) &&
            ContainsRect(track, x, y)) {
            dragging_ = true;
            const bool horizontal = HorizontalList();
            const float point = horizontal ? x : y;
            const float first = horizontal ? thumb.left : thumb.top;
            const float last = horizontal ? thumb.right : thumb.bottom;
            drag_offset_ = point >= first && point < last ? point - first : (last - first) * 0.5f;
            DragScrollbar(x, y);
        }
        Invalidate();
    }

    void MouseUp(float x, float y, bool shift) {
        if (column_resize_.Active() || pressed_column_) {
            file_renderer_.ResizeColumn(column_resize_, x, FileColumnWidths());
            const auto column = pressed_column_;
            CancelColumnPress();
            UpdateHover(x, y);
            if (column) {
                const auto hit = HitHeader(x, y);
                if (hit.region == HitTestResult::ColumnHeader && hit.column == *column) {
                    ApplyHeaderSort(order_.sort_column, order_.sort_direction, order_.secondary_sort, *column, shift);
                    RefreshProjection();
                }
            }
            Invalidate();
            return;
        }
        const auto picked = std::exchange(pressed_basket_path_, std::nullopt);
        const Control down = pressed_;
        const int row = pressed_row_;
        const bool drag = dragging_;
        const bool rename = std::exchange(pressed_rename_, false);
        const auto breadcrumb = std::exchange(pressed_breadcrumb_, std::nullopt);
        pressed_ = None;
        pressed_row_ = -1;
        dragging_ = false;
        auto location = down == Locations ? tree_.MouseUp(x, y, Animate()) : std::nullopt;
        if (GetCapture() == window_) ReleaseCapture();
        if (picked) {
            const int chip = HitBasketRemove(x, y);
            if (chip >= 0 && Enabled(BasketMenu) && *picked == basket_.Paths()[static_cast<size_t>(chip)])
                RemoveFromBasket(*picked);
        } else if (down == Locations) {
            NavigateTree(std::move(location));
            ScheduleFrame();
        } else if (down == Address && breadcrumb && Enabled(Address)) {
            const int crumb = HitBreadcrumb(x, y);
            if (crumb >= 0 && breadcrumbs_[static_cast<size_t>(crumb)].path == *breadcrumb && *breadcrumb != AddressDirectory())
                StartLoad(*breadcrumb, PickerNavigation::Parent);
        } else if (!drag && down != None && down == Hit(x, y)) {
            if (down != Files) Invoke(down);
            else if (row >= 0 && row == HitRow(x, y)) {
                last_clicked_row_ = row;
                const bool filtered = basket_enabled_ && !filename_query_.empty() && !EntryAt(row).is_dir;
                const int source = file_view_.SourceIndex(row);
                Select(row, GetKeyState(VK_SHIFT) < 0, GetKeyState(VK_CONTROL) < 0);
                clicked_filtered_basket_row_ = filtered && selection_.contains(source);
                if (rename && HitName(row, x, y))
                    rename_click_due_ = GetTickCount64() + GetDoubleClickTime();
            }
        }
        Invalidate();
    }

    HWND CreateEdit(Control id, const wchar_t* text) {
        HWND edit = CreateChildEdit(window_, text);
        if (!edit) return nullptr;
        SetWindowLongPtrW(edit, GWLP_ID, id);
        SetWindowTheme(edit, L"", L"");
        SendMessageW(edit, EM_SETLIMITTEXT, 32767, 0);
        SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
        if (!SetWindowSubclass(edit, EditProc, 1, reinterpret_cast<DWORD_PTR>(this))) {
            DestroyWindow(edit);
            return nullptr;
        }
        return edit;
    }

    static LRESULT CALLBACK EditProc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR ref) {
        auto& self = *reinterpret_cast<PickerWindow*>(ref);
        if (message == WM_NCHITTEST && edit == self.query_edit_ &&
            (!self.query_open_ || self.query_opacity_ <= 0.0f)) return HTTRANSPARENT;
        TrackDialogEditComposition(edit, message);
        if (edit == self.rename_edit_ && HandleFileNamePaste(edit, message, wparam)) return 0;
        if (!DialogEditComposing(edit)) {
            if (message == WM_SYSKEYDOWN && self.Shortcut(wparam, true)) return 0;
            if (message == WM_KEYDOWN) {
                if (self.Shortcut(wparam)) return 0;
                if (wparam == VK_RETURN) {
                    if (edit == self.rename_edit_) { self.FinishRename(true); SetFocus(self.window_); }
                    else if (edit == self.address_) self.AddressEnter();
                    else if (edit == self.query_edit_) {
                        self.focus_ = Files;
                        SetFocus(self.window_);
                    }
                    else self.Submit();
                    return 0;
                }
                if (wparam == VK_ESCAPE) {
                    if (edit == self.rename_edit_) { self.FinishRename(false); SetFocus(self.window_); }
                    else if (edit == self.address_ && !self.waiting_ && !self.file_operation_) self.EndAddressEdit();
                    else if (edit == self.query_edit_ && !self.waiting_ && !self.file_operation_) self.ToggleQuery();
                    else self.CancelPicker();
                    return 0;
                }
                if (wparam == VK_TAB) {
                    if (edit == self.rename_edit_) self.FinishRename(true);
                    self.MoveFocus(GetKeyState(VK_SHIFT) < 0);
                    return 0;
                }
                if (edit == self.filename_ && self.basket_enabled_ && wparam == VK_DOWN &&
                    self.CanPick() && self.Size() && !self.filename_query_.empty()) {
                    self.focus_ = Files;
                    self.cursor_ = self.cursor_ < 0 ? 0 : self.cursor_;
                    self.keyboard_file_focus_ = true;
                    SetFocus(self.window_);
                    self.RevealCursor();
                    return 0;
                }
            }
            if (message == WM_CHAR && (wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_TAB)) return 0;
        }
        const auto foreground = self.Foreground();
        const auto background = self.Background();
        auto* format = self.compositor_.TextFormat();
        LRESULT result = 0;
        if (HandleChildEditMessage(self.compositor_, format, foreground, background,
            ChildEditBackBrush(self.edit_brush_), edit, message, wparam, lparam, result)) return result;
        return DefPresentedChildEditProc(self.compositor_, format, foreground, background, edit, message, wparam, lparam);
    }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<PickerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<PickerWindow*>(reinterpret_cast<CREATESTRUCTW*>(lparam)->lpCreateParams);
            self->window_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->Handle(message, wparam, lparam) : DefWindowProcW(hwnd, message, wparam, lparam);
    }

    LRESULT Handle(UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == EditMotionFrameMessage()) {
            if (frame_.Consume(window_, wparam)) TickFrame();
            return 0;
        }
        switch (message) {
        case WM_CREATE:
            if (!compositor_.Init(window_, spec_.software_device)) return -1;
            compositor_.RecreateTextFormats(scale_);
            painter_.SetCompositor(&compositor_);
            painter_.SetScale(scale_);
            file_renderer_.SetCompositor(&compositor_);
            file_renderer_.SetScale(scale_);
            file_renderer_.SetIconNotifyWindow(window_);
            file_renderer_.SetListStyle(true, spec_.zebra_rows, false);
            backdrop_ = ApplyBackdrop(window_, dark_);
            edit_brush_ = CreateSolidBrush(ChildEditBackColor(dark_));
            address_ = CreateEdit(Address, spec_.initial_path.c_str());
            query_edit_ = CreateEdit(Query, L"");
            if (has_name_) filename_ = CreateEdit(Name, spec_.filename.c_str());
            if (basket_enabled_) filename_query_ = FilenameQuery(spec_.filename);
            if (!address_ || !query_edit_ || (has_name_ && !filename_)) return -1;
            ShowWindow(address_, SW_HIDE);
            SendMessageW(query_edit_, EM_SETCUEBANNER, TRUE,
                reinterpret_cast<LPARAM>(Get(StringId::FilterPlaceholder).c_str()));
            RecreateFont();
            AddClipboardFormatListener(window_);
            UpdateClipboard();
            return 0;
        case WM_NCCALCSIZE: return 0;
        case WM_NCHITTEST:
            return BorderlessHitTest(window_, lparam, Px(dialog_style::kTitleHeight), Bounds(Close));
        case WM_GETMINMAXINFO: {
            auto& info = *reinterpret_cast<MINMAXINFO*>(lparam);
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoW(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST), &monitor);
            const int work_width = static_cast<int>(monitor.rcWork.right - monitor.rcWork.left);
            const int work_height = static_cast<int>(monitor.rcWork.bottom - monitor.rcWork.top);
            info.ptMinTrackSize = {
                work_width > 0 ? std::min(Pixels(kMinimumWidth), work_width) : Pixels(kMinimumWidth),
                work_height > 0 ? std::min(Pixels(kMinimumHeight), work_height) : Pixels(kMinimumHeight)};
            return 0;
        }
        case WM_SIZE:
            if (wparam == SIZE_MINIMIZED) { StopFrame(); return 0; }
            CancelColumnPress();
            ClearFileTooltip();
            if (compositor_.Dc()) { compositor_.Resize(LOWORD(lparam), HIWORD(lparam)); Layout(); }
            Invalidate();
            return 0;
        case WM_ENTERSIZEMOVE:
            if (spec_.mode == PickerMode::Open) resize_start_ = SizeInDips();
            return 0;
        case WM_SIZING:
            if (spec_.mode == PickerMode::Open) resized_ = true;
            return TRUE;
        case WM_EXITSIZEMOVE:
            if (resized_) {
                resized_ = false;
                const auto size = SizeInDips();
                if (size.cx > 0 && size.cy > 0 && (size.cx != resize_start_.cx || size.cy != resize_start_.cy)) {
                    RegSetKeyValueW(HKEY_CURRENT_USER, kPickerSizeKey, kOpenPickerSizeValue,
                        REG_BINARY, &size, sizeof(size));
                }
            }
            return 0;
        case WM_MOVE:
            compositor_.UpdateTextRenderingParams(MonitorFromWindow(window_, MONITOR_DEFAULTTONEAREST));
            menu_.SetScale(scale_);
            return 0;
        case WM_DPICHANGED: {
            CancelColumnPress();
            ClearFileTooltip();
            scale_ = HIWORD(wparam) / 96.0f;
            const auto& rect = *reinterpret_cast<const RECT*>(lparam);
            compositor_.RecreateTextFormats(scale_);
            painter_.SetScale(scale_);
            file_renderer_.SetScale(scale_);
            menu_.SetScale(scale_);
            RecreateFont();
            SetWindowPos(window_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            Invalidate();
            return 0;
        }
        case WM_SETTINGCHANGE:
        case WM_THEMECHANGED:
            file_renderer_.RefreshMotionPreferences();
            file_surface_.Reset();
            backdrop_ = ApplyBackdrop(window_, dark_);
            if (edit_brush_) DeleteObject(edit_brush_);
            edit_brush_ = CreateSolidBrush(ChildEditBackColor(dark_));
            for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (edit) {
                SynchronizeChildEditBackend(compositor_, edit);
                InvalidateRect(edit, nullptr, TRUE);
            }
            TickFrame();
            Invalidate();
            return 0;
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
            SetTextColor(reinterpret_cast<HDC>(wparam), ChildEditTextColor(dark_));
            SetBkColor(reinterpret_cast<HDC>(wparam), ChildEditBackColor(dark_));
            return reinterpret_cast<LRESULT>(ChildEditBackBrush(edit_brush_));
        case WM_COMMAND:
            if (LOWORD(wparam) == RenameName && HIWORD(wparam) == EN_KILLFOCUS) FinishRename(true);
            if (LOWORD(wparam) == Address && HIWORD(wparam) == EN_KILLFOCUS) EndAddressEdit(false);
            if (LOWORD(wparam) == Query && HIWORD(wparam) == EN_CHANGE && query_open_ && query_edit_) {
                if (auto query = EditValue(query_edit_); query != query_) {
                    query_ = std::move(query);
                    RefreshProjection();
                }
            }
            if (LOWORD(wparam) == Name && HIWORD(wparam) == EN_CHANGE && !updating_filename_) {
                filename_from_selection_ = false;
                if (basket_enabled_ && filename_) {
                    if (auto query = FilenameQuery(EditValue(filename_)); query != filename_query_) {
                        filename_query_ = std::move(query);
                        RefreshProjection();
                    }
                } else selection_.clear();
                QueueSnapshot();
                notice_.clear();
            }
            if (HIWORD(wparam) == EN_CHANGE || HIWORD(wparam) == EN_SETFOCUS || HIWORD(wparam) == EN_KILLFOCUS)
                Invalidate();
            return 0;
        case WM_TIMER:
            if (wparam == kWatchTimer) {
                Watch();
                if (rename_click_due_ && GetTickCount64() >= rename_click_due_) {
                    rename_click_due_ = 0;
                    if (GetFocus() == window_ && focus_ == Files && cursor_ == last_clicked_row_)
                        RunCommand(PickerCommand::Rename);
                }
                if (window_ && (HasToolTip(hover_) || hovered_basket_chip_ >= 0) && !tooltip_painted_ &&
                    GetTickCount64() - hover_started_ >= 500) { tooltip_painted_ = true; Invalidate(); }
            }
            else if (wparam == kFrameTimer) TickFrame();
            // The watch timer also covers a failed or delayed hover timer.
            if ((wparam == kWatchTimer || wparam == kFileTooltipTimer) && window_ &&
                file_tooltip_due_ && GetTickCount64() >= file_tooltip_due_) Invalidate();
            return 0;
        case kPublishSnapshot:
            if (snapshot_queued_) PublishSnapshot();
            return 0;
        case kPickerListingReady:
            if (request_ && request_->token == wparam) ApplyListing();
            else ApplyTreeListing(wparam);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                CancelColumnPress();
                ClearHover();
                menu_.DismissForDeactivation(reinterpret_cast<HWND>(lparam));
            }
            else if (ready_ && !done_) FocusInitialControl();
            Invalidate();
            return 0;
        case WM_WINDOWPOSCHANGING:
            // Hand off after the fade, while the picker still owns the foreground.
            if (done_ && spec_.on_foreground_close &&
                (reinterpret_cast<const WINDOWPOS*>(lparam)->flags & SWP_HIDEWINDOW) && GetForegroundWindow() == window_) {
                spec_.on_foreground_close();
            }
            break;
        case WM_SYSKEYDOWN:
            if (Shortcut(wparam, true)) return 0;
            break;
        case WM_KEYDOWN:
            if (Shortcut(wparam)) return 0;
            if (wparam == VK_TAB) MoveFocus(GetKeyState(VK_SHIFT) < 0);
            else if (wparam == VK_ESCAPE && focus_ == Files && query_open_ && !waiting_ && !file_operation_) ToggleQuery();
            else if (wparam == VK_ESCAPE) CancelPicker();
            else if (focus_ == Files) {
                keyboard_file_focus_ = true;
                ListKey(wparam);
                Invalidate();
            }
            else if (focus_ == Locations && Enabled(Locations)) {
                NavigateTree(tree_.Key(wparam, Animate()));
                ScheduleFrame();
                Invalidate();
            }
            else if (wparam == VK_RETURN || wparam == VK_SPACE) Invoke(static_cast<Control>(focus_));
            return 0;
        case WM_CHAR:
            if (focus_ == Files) SearchPrefix(static_cast<wchar_t>(wparam));
            return 0;
        case WM_MOUSEHWHEEL:
        case WM_MOUSEWHEEL: {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(window_, &point);
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const auto x = static_cast<float>(point.x), y = static_cast<float>(point.y);
            const float wheel = (message == WM_MOUSEHWHEEL ? 1 : -1) *
                GET_WHEEL_DELTA_WPARAM(wparam) / static_cast<float>(WHEEL_DELTA);
            if (message == WM_MOUSEWHEEL && ContainsRect(Bounds(Locations), x, y) && Enabled(Locations)) {
                tree_.Scroll(wheel, lines, Animate());
                ScheduleFrame();
                Invalidate();
                return 0;
            }
            if (request_ || !ContainsRect(Bounds(Files), x, y) ||
                (message == WM_MOUSEHWHEEL && !HorizontalList())) return 0;
            if (message == WM_MOUSEWHEEL && (GET_KEYSTATE_WPARAM(wparam) & (MK_CONTROL | MK_SHIFT))) {
                if (Enabled(View)) {
                    const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
                    if (auto mode = ViewModeForWheel(file_view_.view_mode, delta, view_wheel_accum_))
                        SetViewMode(*mode, true);
                }
                return 0;
            }
            view_wheel_accum_ = 0;
            const auto metrics = FileLayout(0).Metrics();
            const float step = lines == WHEEL_PAGESCROLL ? ScrollExtent() :
                (HorizontalList() ? metrics.cell_width / 3.0f : metrics.cell_height) * static_cast<float>(lines);
            if (step > 0.0f) ScrollBy(wheel * step);
            return 0;
        }
        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT && reinterpret_cast<HWND>(wparam) == window_) {
                POINT point{};
                if (column_resize_.Active() || (GetCursorPos(&point) && ScreenToClient(window_, &point) &&
                    HitHeader(static_cast<float>(point.x), static_cast<float>(point.y)).region == HitTestResult::ColumnDivider)) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        case WM_MOUSEMOVE: {
            const float x = static_cast<float>(GET_X_LPARAM(lparam)), y = static_cast<float>(GET_Y_LPARAM(lparam));
            UpdateHover(x, y);
            tree_.MouseMove(y, IsHighContrast());
            if ((column_resize_.Active() || pressed_column_) && !(wparam & MK_LBUTTON)) CancelColumnPress();
            else if (column_resize_.Active()) file_renderer_.ResizeColumn(column_resize_, x, FileColumnWidths());
            else if (dragging_) DragScrollbar(x, y);
            TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, window_, 0};
            TrackMouseEvent(&track);
            Invalidate();
            return 0;
        }
        case WM_MOUSELEAVE:
            ClearHover();
            Invalidate();
            return 0;
        case WM_CLIPBOARDUPDATE: UpdateClipboard(); return 0;
        case WM_CONTEXTMENU:
            if (reinterpret_cast<HWND>(wparam) == window_) ShowFileMenu({GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)});
            return 0;
        case WM_LBUTTONDOWN:
            MouseDown(static_cast<float>(GET_X_LPARAM(lparam)), static_cast<float>(GET_Y_LPARAM(lparam)));
            return 0;
        case WM_LBUTTONUP:
            MouseUp(static_cast<float>(GET_X_LPARAM(lparam)), static_cast<float>(GET_Y_LPARAM(lparam)),
                    (wparam & MK_SHIFT) != 0);
            return 0;
        case WM_LBUTTONDBLCLK: {
            rename_click_due_ = 0;
            const float x = static_cast<float>(GET_X_LPARAM(lparam)), y = static_cast<float>(GET_Y_LPARAM(lparam));
            if (const auto hit = HitHeader(x, y); hit.region == HitTestResult::ColumnDivider) {
                AutoFitColumn(hit.index);
                return 0;
            } else if (hit.region == HitTestResult::ColumnHeader) {
                MouseDown(x, y);
                return 0;
            }
            const int row = HitRow(x, y);
            const int previous = std::exchange(last_clicked_row_, -1);
            if (std::exchange(clicked_filtered_basket_row_, false) && ContainsRect(rows_, x, y)) Submit();
            else if (row >= 0 && row == previous) ActivateRow(row);
            else if (const auto hit = Hit(x, y); hit == Files || hit == Locations) MouseDown(x, y);
            return 0;
        }
        case WM_CAPTURECHANGED:
        case WM_CANCELMODE:
            CancelColumnPress();
            pressed_rename_ = false;
            pressed_ = None;
            pressed_breadcrumb_.reset();
            pressed_basket_path_.reset();
            pressed_row_ = -1;
            dragging_ = false;
            tree_.CancelPointer();
            Invalidate();
            return 0;
        case WM_CLOSE: CancelPicker(); return 0;
        case WM_SHOWWINDOW:
            if (!wparam) { StopFrame(); file_renderer_.SharedThumbnailCache()->Evict(); }
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window_, &paint);
            Render();
            EndPaint(window_, &paint);
            return 0;
        }
        case WM_ERASEBKGND: return 1;
        case WM_DESTROY:
            done_ = true;
            file_renderer_.SetIconNotifyWindow(nullptr);
            RemoveClipboardFormatListener(window_);
            // GetMessage can dispatch a sent WM_CLOSE without returning a queued message.
            PostThreadMessageW(GetCurrentThreadId(), WM_NULL, 0, 0);
            if (request_) request_->cancelled.store(true, std::memory_order_relaxed);
            frame_.Cancel(window_);
            menu_.Dismiss();
            for (HWND edit : {address_, filename_, query_edit_, rename_edit_}) if (IsWindow(edit)) DestroyWindow(edit);
            compositor_.Shutdown();
            return 0;
        case WM_NCDESTROY: {
            const HWND window = window_;
            window_ = nullptr;
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            return DefWindowProcW(window, message, wparam, lparam);
        }
        }
        return DefWindowProcW(window_, message, wparam, lparam);
    }

    bool IsMultiSelectEntry(const fs::DirEntry& entry) const {
        return spec_.select_files_and_folders || entry.is_dir == (spec_.mode == PickerMode::Folder);
    }

    bool CanSelectMultiple() const {
        return multiple_ && (spec_.multiselect_directory.empty() ||
            path::EqualInsensitive(directory_, spec_.multiselect_directory));
    }

    const FilePickerSpec& spec_;
    D2D1_COLOR_F accent_{};
    bool dark_ = false, has_name_ = false, multiple_ = false, basket_enabled_ = false;
    ULONGLONG first_frame_deadline_ = 0;
    HWND last_handoff_foreground_ = nullptr;
    int view_wheel_accum_ = 0;
    HWND window_ = nullptr, source_ = nullptr, modal_owner_ = nullptr, address_ = nullptr, filename_ = nullptr, query_edit_ = nullptr, rename_edit_ = nullptr;
    HBRUSH edit_brush_ = nullptr;
    HFONT font_ = nullptr;
    Compositor compositor_;
    MainRenderer file_renderer_;
    fluent::Painter painter_;
    FluentMenu menu_;
    FilePickerTree tree_;
    EditFrameScheduler frame_;
    SmoothScroll scroll_;
    BinaryTransition query_motion_;
    SurfaceTransition file_surface_;
    Listing request_;
    std::shared_ptr<ops::PickerFileOperations> operations_;
    std::shared_ptr<ops::PickerFileOperation> file_operation_;
    FilePickerResult result_;
    PaneViewModel file_view_;
    PickerFolderView order_;
    struct FolderColumns {
        std::array<float, 4> dividers{};
        model::DetailsColumnPrefs columns;
    };
    std::unordered_map<std::wstring, FolderColumns> folder_columns_;
    MainRenderer::ColumnResize column_resize_;
    std::optional<SortColumn> pressed_column_;
    int file_tooltip_source_ = -1;
    uint64_t file_tooltip_due_ = 0;
    std::wstring file_tooltip_;
    FilePickerBasket basket_;
    std::unordered_set<int> basket_sources_;
    std::vector<D2D1_RECT_F> basket_chips_;
    std::optional<std::wstring> pressed_basket_path_;
    int hovered_basket_chip_ = -1;
    std::wstring query_, query_error_, filename_query_;
    std::vector<std::wstring> back_history_, forward_history_;
    std::vector<MainRenderer::BreadcrumbPlaced> breadcrumbs_;
    std::vector<BinaryTransition> breadcrumb_hover_;
    std::optional<std::wstring> pressed_breadcrumb_;
    std::unordered_set<int> selection_; // Indices in the directory snapshot.
    std::wstring directory_, initial_directory_, last_filesystem_directory_, notice_, prefix_;
    std::optional<std::wstring> navigation_target_;
    std::wstring operation_reveal_, reveal_name_;
    bool pressed_rename_ = false;
    bool clicked_filtered_basket_row_ = false;
    bool operation_rename_ = false, file_prompt_open_ = false, context_selection_ = false, reselect_reveal_ = false;
    std::wstring title_, primary_label_, cancel_label_, windows_label_, name_label_;
    std::optional<FolderChange> folder_change_;
    std::optional<bool> pending_close_;
    std::optional<FilePickerSnapshot> published_snapshot_;
    bool snapshot_queued_ = false, ready_ = false;
    std::array<D2D1_RECT_F, Count> controls_{};
    D2D1_RECT_F rows_{}, notice_rect_{}, name_label_rect_{};
    D2D1_RECT_F query_slot_{}, query_frame_{};
    float query_opacity_ = 0.0f;
    float footer_top_ = 0.0f;
    size_t applied_filter_ = 0, filter_index_ = 0;
    uint64_t prefix_time_ = 0, hover_started_ = 0, rename_click_due_ = 0;
    uint64_t conflict_token_ = 0;
    float scale_ = 1.0f, offset_ = 0.0f, drag_offset_ = 0.0f;
    SIZE resize_start_{};
    int focus_ = Files, cursor_ = -1, anchor_ = -1, pressed_row_ = -1;
    int last_clicked_row_ = -1;
    Control pressed_ = None, hover_ = None, tooltip_control_ = None;
    std::optional<D2D1_POINT_2F> pointer_;
    std::array<BinaryTransition, Count> control_hover_{};
    BinaryTransition file_scrollbar_hover_, tooltip_hover_, filename_focus_;
    uint64_t frame_now_ = 0;
    bool frame_animate_ = false, interaction_pending_ = false, snap_motion_ = false, keyboard_file_focus_ = false;
    bool done_ = false, accepted_ = false, backdrop_ = false, loaded_ = false, filtered_ = false, waiting_ = false;
    bool cancelling_ = false, submit_locked_ = false, updating_filename_ = false, filename_from_selection_ = false;
    bool initial_focus_ = false;
    bool address_editing_ = false;
    bool dragging_ = false, resized_ = false;
    bool clipboard_files_ = false, show_new_label_ = true, tooltip_painted_ = false;
    bool type_filtered_ = false, query_open_ = false, show_order_labels_ = false;
    bool wrap_custom_button_ = false;
    bool cancel_after_operation_ = false;
};

} // namespace

bool ShowFilePicker(HWND source, const FilePickerSpec& spec, bool dark,
                    D2D1_COLOR_F accent, FilePickerResult& result) {
    return PickerWindow(spec, dark, accent).Show(source, result);
}

bool DeferFilePickerHide(HWND picker, HWND target, ULONGLONG& deadline) {
    if (!target) return false;
    const HWND foreground = GetForegroundWindow();
    const auto now = GetTickCount64();
    if (!deadline) {
        if (foreground != picker) return false;
        deadline = now + 750;
    }
    if (foreground && foreground != picker) {
        // Destroying this thread's still-active window can activate a different
        // window. Let the queued deactivation finish before closing it.
        if (foreground != target || GetActiveWindow() != picker) return false;
    }
    if (now >= deadline) return false;
    if (foreground == picker && IsWindowEnabled(target)) SetForegroundWindow(target);
    return true;
}

} // namespace pulse::ui
