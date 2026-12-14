// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "animation_snapshot.h"
#include "../common/windows_compat.h"
#include "../ui/dialog_style.h"
#include "../ui/file_picker_dialog.h"
#include "../ui/file_row_tooltip.h"
#include "../ui/ui_renderer.h"

namespace pulse::ui {

inline bool CheckPickerDividerInput(const std::filesystem::path& directory) {
    FilePickerSpec spec;
    spec.initial_path = directory.wstring();
    spec.software_device = true;
    PickerFolderView view;
    view.column_dividers = {120, 130, 96, 0};
    spec.folder_view = [&](const std::wstring&) { return view; };
    HWND picker = nullptr;
    bool finished = false, passed = false;
    const auto deadline = GetTickCount64() + 8000;
    spec.should_close = [&] { return finished || GetTickCount64() >= deadline; };
    spec.on_ready = [&](HWND window) {
        picker = window;
        const int dpi = static_cast<int>(compat::WindowDpi(window));
        SetWindowPos(window, nullptr, 0, 0, MulDiv(1120, dpi, 96), MulDiv(710, dpi, 96),
            SWP_NOZORDER | SWP_NOMOVE | SWP_NOACTIVATE);
    };
    spec.on_snapshot = [&](const FilePickerSnapshot&) {
        if (!picker || finished) return;
        finished = true;
        const float scale = static_cast<float>(compat::WindowDpi(picker)) / 96.0f;
        RECT client{};
        GetClientRect(picker, &client);
        MainRenderer renderer;
        renderer.SetScale(scale);
        // The final divider is anchored to the right edge by the saved Size width.
        const float right = static_cast<float>(client.right) - dialog_style::kMargin * scale - 1;
        const auto columns = renderer.DetailsColumns(D2D1::RectF(0, 0, right, 0), view.column_dividers);
        const auto start = static_cast<int>(std::lround(columns.DividerX(columns.count - 2)));
        const auto end = start - static_cast<int>(std::lround(32 * scale));
        const auto y = static_cast<int>(std::lround(156 * scale));
        const auto press = [&](int x) {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            SendMessageW(picker, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
            return GetCapture() == picker && GetCursor() == LoadCursorW(nullptr, IDC_SIZEWE);
        };
        const bool captured = press(start);
        SendMessageW(picker, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(end, y));
        SendMessageW(picker, WM_LBUTTONUP, 0, MAKELPARAM(end, y));
        const bool moved = GetCapture() != picker && press(end);
        SendMessageW(picker, WM_CANCELMODE, 0, 0);
        passed = captured && moved && GetCapture() != picker && !press(start);
        SendMessageW(picker, WM_CANCELMODE, 0, 0);
    };
    FilePickerResult result;
    const bool accepted = ShowFilePicker(nullptr, spec, false, HexColor(0x0078D4), result);
    return passed && !accepted && result.paths.empty();
}

inline bool CheckPickerList(Compositor& compositor, const std::filesystem::path& output) {
    MainRenderer renderer;
    renderer.SetCompositor(&compositor);
    renderer.SetScale(1.0f);
    bool passed = true;
    const auto check = [&](bool ok, const char* label) {
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
        passed &= ok;
    };
    PaneViewModel pane;
    pane.embedded_picker = true;
    pane.show_item_actions = false;
    pane.path = L"C:\\Picker fixture";
    auto entries = std::make_shared<std::vector<fs::DirEntry>>(2);
    entries->front().name = L"项目资料 - 文件选择器悬停时应当显示完整的文件名 - "
        L"Final drawings and installation instructions (revision 2026.12).pdf";
    entries->back().name = L"short.txt";
    pane.snapshot = entries;
    pane.hover_index = 0;
    auto bounds = D2D1::RectF(20, 20, 760, 410);
    const auto theme = MakeTheme(false, HexColor(0x0078D4));
    SurfaceTransition navigation;
    const auto frame = [&](uint64_t now, std::wstring_view label, const wchar_t* name, bool animate = true) {
        auto* dc = compositor.Dc();
        dc->BeginDraw();
        dc->Clear(theme.surface_card);
        renderer.DrawEmbeddedFileView(pane, bounds, theme, true, 0, -1, false,
            navigation, pane.path, false, [] {});
        renderer.DrawTooltip({label, {590, 73}, HitTestResult::Row, 0}, bounds, theme, now, animate);
        passed &= SUCCEEDED(dc->EndDraw());
        if (name) passed &= WriteAnimationSnapshot(compositor, output / name);
        return renderer.SurfaceAnimating();
    };
    const bool motion = renderer.MotionEnabled() && !IsHighContrast();
    for (const auto mode : {ViewMode::Details, ViewMode::MediumIcons}) {
        pane.view_mode = mode;
        const auto prefix = mode == ViewMode::Details ? L"details" : L"icons";
        const auto shot = [&](const wchar_t* suffix) { return std::wstring(prefix) + suffix + L".png"; };
        frame(0, {}, nullptr);
        const FileRowTooltipContext context{pane.path, mode};
        const auto label = FileRowTooltip(renderer, entries->front(), context);
        check(label == entries->front().name, "truncated picker item exposes its complete name and extension");
        check(FileRowTooltip(renderer, entries->back(), context).empty(), "fully visible file needs no redundant hint");
        const bool entering = frame(100, label, nullptr);
        const bool middle = frame(125, label, shot(L"-tooltip-in").c_str());
        const bool visible = frame(210, label, shot(L"-tooltip-shown").c_str());
        const bool leaving = frame(220, {}, nullptr);
        const bool fading = frame(245, {}, shot(L"-tooltip-out").c_str());
        const bool ended = frame(350, {}, shot(L"-tooltip-gone").c_str());
        check(entering == motion && middle == motion && !visible && leaving == motion && fading == motion && !ended,
            "picker tooltip fades in and out and releases the frame scheduler");
        check(!frame(400, label, nullptr, false) && !frame(401, {}, nullptr, false),
            "picker can settle an interrupted tooltip with motion disabled");
    }
    pane.view_mode = ViewMode::Details;
    for (const bool configured : {false, true}) {
        if (configured) pane.details_columns = model::DefaultDetailsColumns();
        const auto before = renderer.DetailsColumns(bounds, pane);
        const float edge = before.DividerX(0);
        HitTestResult divider, name, date;
        renderer.HitTestColumnHeader(pane, bounds, edge + 3.0f, divider);
        renderer.HitTestColumnHeader(pane, bounds, edge - 8.0f, name);
        renderer.HitTestColumnHeader(pane, bounds, edge + 8.0f, date);
        check(before.count >= 3 && divider.region == HitTestResult::ColumnDivider && divider.index == 0 &&
            name.region == HitTestResult::ColumnHeader && name.column == SortColumn::Name &&
            date.region == HitTestResult::ColumnHeader && date.column == SortColumn::Mtime,
            "header distinguishes a resize from sorting either neighbour");
        MainRenderer::ColumnWidths widths{pane.details_column_dividers, pane.search_column_dividers, pane.details_columns};
        const auto original = widths.details;
        const auto layout = widths.configured;
        auto drag = renderer.BeginColumnResize(bounds, pane, 0, edge + 3.0f);
        renderer.ResizeColumn(drag, edge + 3.0f, widths);
        check(drag.Active() && !drag.moved && widths.details == original && widths.configured == layout,
            "a stationary press in the divider hit area leaves automatic sizing alone");
        renderer.ResizeColumn(drag, edge - 48.0f, widths);
        check(drag.moved && (configured ? widths.details == original : widths.configured == layout),
            "dragging updates only the active layout");
        const auto after = renderer.DetailsColumns(bounds, pane);
        check(std::abs(after.DividerX(0) - edge + 48.0f) < 1.0f &&
            std::abs(after.DividerX(1) - before.DividerX(1)) < 1.0f, "drag moves only the shared column edge");
        frame(500, {}, configured ? L"configured-resized.png" : L"default-resized.png");
        renderer.AutoFitColumn(bounds, pane, 0, widths);
        check(std::abs(renderer.DetailsColumns(bounds, pane).DividerX(0) - edge) < 1.0f,
            "double-click restores fitted widths on both sides");
    }
    MainRenderer::ColumnWidths{pane.details_column_dividers, pane.search_column_dividers, pane.details_columns}.ApplyLayout({});
    check(!pane.details_columns.configured && pane.details_column_dividers == std::array<float, 4>{},
        "reset columns also restores automatic widths after leaving a configured layout");
    bounds.right = bounds.left + 270.0f;
    frame(600, {}, nullptr);
    auto short_name = entries->back();
    short_name.mtime = {0, 30500000};
    const auto narrow = FileRowTooltip(renderer, short_name, {pane.path, pane.view_mode});
    check(narrow.starts_with(short_name.name) && narrow.size() > short_name.name.size(),
        "narrow picker preserves the modification time when the date column is hidden");
    renderer.SetCompositor(nullptr);
    return passed;
}

} // namespace pulse::ui
