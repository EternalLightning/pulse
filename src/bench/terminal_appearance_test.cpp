// SPDX-License-Identifier: Apache-2.0
#include "../app/app_internal.h"
#include "../app/app_terminal.h"
#include "../app/app_ui_schedule.h"
#include "../common/user_storage.h"
#include "../ui/terminal_surface.h"
#include "../ui/typography.h"
#include "terminal_menu_cases.h"
#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <thread>

namespace pulse::ui {

struct TerminalScrollbackTest {
    static bool LoadOutput(TerminalSurface& surface) {
        surface.columns_ = 30;
        surface.rows_ = 8;
        surface.terminal_ = vterm_new(surface.rows_, surface.columns_);
        if (!surface.terminal_) return false;
        surface.screen_ = vterm_obtain_screen(surface.terminal_);
        surface.status_ = ops::TerminalProcess::Status::Running;
        vterm_screen_reset(surface.screen_, 1);
        constexpr std::string_view output = "Selected text\r\n(https://sass-lang.com/d/color-functions).\r\n"
            "http://localhost:1234\r\nfile:///C:/test";
        vterm_input_write(surface.terminal_, output.data(), output.size());
        vterm_screen_flush_damage(surface.screen_);
        return true;
    }

    static POINT Point(const TerminalSurface& surface, const D2D1_RECT_F& bounds, int row, int col) {
        return {static_cast<LONG>(bounds.left + (col + 0.5f) * surface.cell_width_),
            static_cast<LONG>(bounds.top + (row + 0.5f) * surface.cell_height_)};
    }

    static bool PromptSeen(const TerminalSurface& surface) { return !surface.last_prompt_.empty(); }
    static std::string ReadInput(TerminalSurface& surface) {
        char bytes[64]{};
        return {bytes, vterm_output_read(surface.terminal_, bytes, sizeof(bytes))};
    }
    static bool HasChildProcess(const TerminalSurface& surface) { return surface.process_.HasChildProcesses(); }

    static bool RetainsViewportAtCapacity() {
        TerminalSurface surface;
        VTermScreenCell cell{};
        for (int i = 0; i < 1600; ++i) TerminalSurface::PushLine(1, &cell, &surface);
        const auto size = surface.history_.size();
        surface.offset_ = 2 * surface.cell_height_;
        TerminalSurface::PushLine(1, &cell, &surface);
        if (surface.history_.size() != size || surface.offset_ != 3 * surface.cell_height_) return false;
        surface.offset_ = surface.MaxScroll();
        TerminalSurface::PushLine(1, &cell, &surface);
        if (surface.offset_ != surface.MaxScroll()) return false;
        surface.offset_ = 0;
        TerminalSurface::PushLine(1, &cell, &surface);
        return surface.offset_ == 0;
    }
};

} // namespace pulse::ui

namespace {

using namespace pulse;

LRESULT CALLBACK Receive(HWND hwnd, UINT message, WPARAM wp, LPARAM lp) {
    if (message == ops::kTerminalUpdated) {
        if (auto* state = GetAppState(hwnd)) {
            LRESULT result = 0;
            HandleEmbeddedTerminalMessage(*state, message, wp, lp, result);
        }
        return 0;
    }
    return DefWindowProcW(hwnd, message, wp, lp);
}

bool Check(bool passed, const char* name) {
    std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", name);
    return passed;
}

template<class Read>
bool ReadFramePixels(ui::Compositor& compositor, Read read) {
    if (!compositor.CaptureFrame()) return false;
    auto* frame = compositor.FrameCopy();
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        frame->GetPixelFormat());
    ui::ComPtr<ID2D1Bitmap1> pixels;
    if (FAILED(compositor.Dc()->CreateBitmap(frame->GetPixelSize(), nullptr, 0, properties, &pixels)) ||
        FAILED(pixels->CopyFromBitmap(nullptr, frame, nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(pixels->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;
    read(mapped);
    pixels->Unmap();
    return true;
}

bool SelectionContainsInk(ui::Compositor& compositor, POINT first, POINT last) {
    int differing = 0;
    return ReadFramePixels(compositor, [&](const D2D1_MAPPED_RECT& mapped) {
        // The selected blank cell after the text gives the actual composited fill.
        const auto* fill = mapped.bits + last.y * mapped.pitch + 4 * last.x;
        for (int y = first.y - 5; y <= first.y + 5; ++y) {
            for (int x = first.x; x < last.x - 8; ++x) {
                const auto* pixel = mapped.bits + y * mapped.pitch + 4 * x;
                if (std::abs(pixel[0] - fill[0]) + std::abs(pixel[1] - fill[1]) + std::abs(pixel[2] - fill[2]) > 70)
                    ++differing;
            }
        }
    }) && differing > 20;
}

bool TerminalSelectionAndLinks(AppState& state, ui::TerminalSurface& surface, const D2D1_RECT_F& bounds,
                               const std::filesystem::path& output) {
    using Screen = ui::TerminalScrollbackTest;
    using Launch = ops::TerminalMenuTestProbe;
    if (!Check(Screen::LoadOutput(surface), "load isolated terminal link output")) return false;
    const auto paint = [&](const ui::Theme& theme) {
        auto* dc = state.compositor.Dc();
        dc->BeginDraw();
        dc->Clear(theme.bg);
        surface.Draw(state.compositor, theme, bounds, 1.0f, false, false, false);
        return SUCCEEDED(dc->EndDraw());
    };
    const auto dark = ui::IsHighContrast() ? ui::MakeHighContrastTheme() : ui::MakeTheme(true, ui::HexColor(0x76BAFF));
    if (!paint(dark)) return false;
    const auto point = [&](int row, int col) { return Screen::Point(surface, bounds, row, col); };
    const auto first = point(0, 0), last = point(0, 13);
    surface.Select(static_cast<float>(first.x), static_cast<float>(first.y), bounds, false);
    surface.Select(static_cast<float>(last.x), static_cast<float>(last.y), bounds, true);
    bool pass = Check(surface.SelectedText() == L"Selected text " && paint(dark) &&
        SelectionContainsInk(state.compositor, first, last) &&
        state.compositor.SaveSnapshot((output / L"selection-dark.png").c_str()), "selected glyphs remain visible on the dark fill");
    const auto light = ui::IsHighContrast() ? ui::MakeHighContrastTheme() : ui::MakeTheme(false, ui::HexColor(0x76BAFF));
    pass &= Check(paint(light) && SelectionContainsInk(state.compositor, first, last) &&
        state.compositor.SaveSnapshot((output / L"selection-light.png").c_str()), "selected glyphs remain visible on the light fill");

    const auto mouse = [&](UINT msg, WPARAM buttons, POINT at) {
        LRESULT result = 0;
        return HandleEmbeddedTerminalMessage(state, msg, buttons, MAKELPARAM(at.x, at.y), result);
    };
    const auto click = [&](POINT down, POINT up, WPARAM modifiers) {
        mouse(WM_LBUTTONDOWN, MK_LBUTTON | modifiers, down);
        mouse(WM_LBUTTONUP, modifiers, up);
    };
    const auto capture_suffix = [&](std::vector<uint8_t>& pixels) {
        const auto left = point(0, 8);
        const auto right = point(0, 14);
        return paint(dark) && ReadFramePixels(state.compositor, [&](const D2D1_MAPPED_RECT& mapped) {
            for (int y = left.y - 5; y <= left.y + 5; ++y) {
                const auto* line = mapped.bits + y * mapped.pitch;
                pixels.insert(pixels.end(), line + 4 * left.x, line + 4 * right.x);
            }
        });
    };
    click(point(0, 4), point(0, 4), 0);
    std::vector<uint8_t> initial;
    bool stationary = capture_suffix(initial) && !initial.empty();
    mouse(WM_LBUTTONDOWN, MK_LBUTTON, point(0, 4));
    for (const int column : {5, 7, 2}) {
        mouse(WM_MOUSEMOVE, MK_LBUTTON, point(0, column));
        std::vector<uint8_t> frame;
        stationary &= surface.HasSelection() && capture_suffix(frame) && initial == frame;
    }
    mouse(WM_LBUTTONUP, 0, point(0, 2));
    pass &= Check(stationary, "dragging and reversing a partial selection leaves the text on the same pixels");
    Launch::Capture(state.ops);
    click(point(1, 6), point(2, 5), MK_CONTROL);
    pass &= Check(Launch::TakeLink(state.ops, L"https://sass-lang.com/d/color-functions") && surface.HasSelection(),
        "Ctrl-click queues the complete wrapped HTTPS link and keeps the selection");
    click(point(3, 16), point(3, 16), MK_CONTROL);
    pass &= Check(Launch::TakeLink(state.ops, L"http://localhost:1234"), "Ctrl-click queues localhost with its port");
    click(point(3, 4), point(4, 5), MK_CONTROL);
    click(point(4, 5), point(4, 5), MK_CONTROL);
    click(point(3, 6), point(3, 15), 0);
    pass &= Check(Launch::Empty(state.ops) && surface.HasSelection(),
        "different release target, file scheme and plain click leave link launching inactive");
    Launch::Reset(state.ops);
    return pass;
}

template<typename Predicate>
bool WaitFor(Predicate predicate, uint64_t timeout) {
    const uint64_t end = GetTickCount64() + timeout;
    do {
        if (predicate()) return true;
        MsgWaitForMultipleObjectsEx(0, nullptr, 15, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
    } while (GetTickCount64() < end);
    return false;
}

bool TerminalControlKeys(AppState& state, ui::TerminalSurface& surface) {
    using Screen = ui::TerminalScrollbackTest;
    const auto ctrl = [&](UINT key, bool translated, bool shift = false) {
        BYTE saved[256]{}, keys[256]{};
        if (!GetKeyboardState(saved)) return false;
        keys[VK_CONTROL] = 0x80;
        if (shift) keys[VK_SHIFT] = 0x80;
        if (!SetKeyboardState(keys)) return false;
        LRESULT result = 0;
        bool handled = HandleEmbeddedTerminalMessage(state, WM_KEYDOWN, key, 1, result);
        if (translated) handled &= HandleEmbeddedTerminalMessage(state, WM_CHAR, key - 'A' + 1, 1, result);
        return SetKeyboardState(saved) && handled;
    };
    if (!Check(Screen::LoadOutput(surface), "prepare keyboard input buffer")) return false;
    bool pass = Check(ctrl('C', false) && Screen::ReadInput(surface) == "\x03",
        "Ctrl+C sends an interrupt on keydown without waiting for WM_CHAR");
    pass &= Check(ctrl('C', true) && ctrl('D', true) && ctrl('H', true) && ctrl('Z', true) &&
        Screen::ReadInput(surface) == "\x03\x04\x08\x1a", "translated Ctrl letters reach the terminal exactly once");
    pass &= Check(ctrl('C', true, true) && Screen::ReadInput(surface).empty(),
        "Ctrl+Shift+C without a selection never interrupts the shell");
    state.terminalFocused = false;
    pass &= Check(!ctrl('C', false) && Screen::ReadInput(surface).empty(),
        "an unfocused terminal leaves Ctrl+C to the file manager");
    state.terminalFocused = true;
    surface.Start(state.hwnd, L"C:\\", true, ops::TerminalShell::WindowsPowerShell, {});
    if (!Check(WaitFor([&] { return Screen::PromptSeen(surface); }, 12000), "start isolated PowerShell")) return false;
    const auto bounds = state.renderer.TerminalBodyRect(1200, 850);
    const auto contains = [&](std::wstring_view text) {
        surface.Select(bounds.left, bounds.top, bounds, false);
        surface.Select(bounds.right, bounds.bottom, bounds, true);
        const auto output = surface.SelectedText();
        surface.ClearSelection();
        return output.find(text) != std::wstring::npos;
    };
    surface.Paste(L"echo ('CTRL_'+'READY'); Start-Sleep -Seconds 30");
    surface.Character(L'\r', false);
    if (!Check(WaitFor([&] { return contains(L"CTRL_READY"); }, 5000), "run a foreground command")) return false;
    pass &= Check(ctrl('C', false) && WaitFor([&] { return !surface.HasForegroundTask(); }, 5000),
        "Ctrl+C interrupts the running command and returns to the prompt");
    surface.Paste(L"echo ('CTRL_'+'RESUMED')");
    surface.Character(L'\r', false);
    pass &= Check(WaitFor([&] { return contains(L"CTRL_RESUMED"); }, 5000),
        "the same shell accepts commands after interruption");
    return pass;
}

} // namespace

int main(int argc, char** argv) {
    using namespace pulse;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool splitter_only = argc == 2 && std::string_view(argv[1]) == "--splitter-width";
    const bool keys_only = argc == 2 && std::string_view(argv[1]) == "--control-keys";
    const bool scrollback_pass = splitter_only || keys_only || Check(ui::TerminalScrollbackTest::RetainsViewportAtCapacity(),
        "incoming output retains a scrolled viewport at capacity and follows the tail at offset zero");
    if (FAILED(OleInitialize(nullptr))) return 2;
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    auto state = std::make_unique<AppState>();
    state->isolatedTest = true;
    state->appPrefs.persist = state->places.persist = state->ctxMenuPrefs.persist = false;
    state->appPrefs.auto_folder_size = false;
    state->window_tabs.EnsureDefault();
    auto& layout = *state->window_tabs.Active();
    state->pane = layout.FocusedPane();
    auto* tab = state->pane->ActiveTab();
    tab->current_path = L"C:\\";
    tab->loading = false;
    tab->SetSnapshot(std::make_shared<const std::vector<fs::DirEntry>>());
    WNDCLASSW wc{};
    wc.lpfnWndProc = Receive;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"PulseTerminalAppearanceFixture";
    RegisterClassW(&wc);
    state->hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        wc.lpszClassName, nullptr, WS_POPUP, -20000, -20000, 1200, 850, nullptr, nullptr, wc.hInstance, nullptr);
    if (!Check(state->hwnd && state->compositor.Init(state->hwnd), "initialize isolated terminal renderer")) return 2;
    ShowWindow(state->hwnd, SW_SHOWNOACTIVATE);
    SetWindowLongPtrW(state->hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state.get()));
    state->core.windows.Add(state->hwnd, state.get());
    state->renderer.SetCompositor(&state->compositor);
    state->renderer.SetScale(1.0f);
    state->compositor.RecreateTextFormats(1.0f);
    layout.terminal = std::make_shared<ui::TerminalSurface>();
    layout.terminal_open = true;
    SyncEmbeddedTerminal(*state);
    state->renderer.SnapTerminalPanel();
    state->terminalFocused = true;
    if (keys_only) {
        const bool pass = TerminalControlKeys(*state, *layout.terminal);
        StopEmbeddedTerminal(layout);
        state->core.windows.Remove(state->hwnd);
        DestroyWindow(state->hwnd);
        state.reset();
        OleUninitialize();
        return pass ? 0 : 1;
    }

    {
        auto other_window = std::make_unique<AppState>(state->core);
        const HWND other = CreateWindowExW(0, wc.lpszClassName, nullptr, WS_POPUP,
            0, 0, 1200, 850, nullptr, nullptr, wc.hInstance, nullptr);
        if (!Check(other != nullptr, "create second window for terminal splitter")) return 2;
        state->core.windows.Add(other, other_window.get());
        other_window->renderer.SetScale(1.0f);
        other_window->renderer.SetTerminalPanelVisible(true);
        other_window->renderer.SnapTerminalPanel();

        const auto root = std::filesystem::absolute(L"bench_data") /
            (L"terminal-width-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        std::error_code error;
        if (!Check(std::filesystem::create_directories(root, error), "create isolated terminal width preferences")) return 2;
        storage::OverrideDefaultRootForTesting(root.wstring());
        state->appPrefs.persist = true;

        constexpr int restored_width = 610;
        app::AppPrefs legacy;
        bool splitter_pass = Check(legacy.FromJson(L"{}", restored_width) &&
            legacy.terminal_panel_width == restored_width, "older settings retain the saved session width");

        const auto initial = state->renderer.DetailsPanelRect(1200, 850);
        const LPARAM press = MAKELPARAM(static_cast<int>(initial.left) + 1, 240);
        LRESULT input_result = 0;
        splitter_pass &= Check(!HandleEmbeddedTerminalMessage(*state, WM_LBUTTONDOWN, MK_LBUTTON, press, input_result) &&
            state->terminalFocused, "pressing the shared splitter preserves terminal keyboard focus");
        HandleLButtonDown(state.get(), state->hwnd, WM_LBUTTONDOWN, MK_LBUTTON, press);
        const auto x = static_cast<int>(1200.0f - state->renderer.Margin() - 630.0f);
        const LPARAM drag = MAKELPARAM(x, 240);
        HandleMouseMove(state.get(), state->hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x - 20, 240));
        HandleMouseMove(state.get(), state->hwnd, WM_MOUSEMOVE, MK_LBUTTON, drag);
        app::AppPrefs reloaded;
        reloaded.persist = false;
        splitter_pass &= Check(state->detailsPanelResizing && !state->appPrefs.SaveDeadline() &&
            state->core.terminal_panel_resize_width == 630 && state->appPrefs.Save() &&
            reloaded.Load(restored_width) && reloaded.terminal_panel_width == app::AppPrefs::kDefaultTerminalPanelWidth,
            "reversing a drag updates the shared preview without persisting its width");
        const bool terminal_handled_release = HandleEmbeddedTerminalMessage(*state, WM_LBUTTONUP, 0, drag, input_result);
        if (!terminal_handled_release) HandleLButtonUp(state.get(), state->hwnd, WM_LBUTTONUP, 0, drag);
        const auto resized = state->renderer.DetailsPanelRect(1200, 850);
        const auto mirrored = other_window->renderer.DetailsPanelRect(1200, 850);
        const auto narrow = other_window->renderer.DetailsPanelRect(780, 850);
        splitter_pass &= Check(!terminal_handled_release && !state->detailsPanelResizing &&
            !state->core.terminal_panel_resize_width && resized.left == mirrored.left &&
            narrow.right > narrow.left && narrow.right - narrow.left < 630.0f &&
            state->appPrefs.terminal_panel_width == 630, "splitter mirrors the preferred width and caps narrow windows");

        const auto due = state->appPrefs.SaveDeadline();
        SyncUiScheduling(*state);
        splitter_pass &= Check(due && state->ui_schedule.deadline == due &&
            WaitFor([&] {
                RunUiDeadlines(*state, GetTickCount64());
                return reloaded.Load(restored_width) && reloaded.terminal_panel_width == 630;
            }, 5000), "releasing the terminal splitter saves its width for a new application instance");

        other_window->window_tabs.EnsureDefault();
        auto& other_tab = *other_window->window_tabs.Active();
        other_tab.terminal = std::make_shared<ui::TerminalSurface>();
        other_tab.terminal_open = true;
        other_window->renderer.SetTerminalPanelWidth(ui::kTerminalWidthDip);
        SyncEmbeddedTerminal(*other_window);
        other_window->renderer.SnapTerminalPanel();
        splitter_pass &= Check(other_window->renderer.DetailsPanelRect(1200, 850).left == resized.left,
            "opening a terminal in another window applies the shared width");

        auto& renderer = other_window->renderer;
        renderer.SetSidebarWidthDip(300);
        ui::WindowViewModel vm;
        vm.terminal = other_tab.terminal.get();
        for (const float scale : {1.0f, 1.25f, 1.5f}) {
            renderer.SetScale(scale);
            const auto resize = [&](float dip, float expected) {
                const float w = dip * scale, h = 850 * scale;
                renderer.TickDetailsPanelAnimation(GetTickCount64(), w, true);
                const auto panel = renderer.DetailsPanelRect(w, h);
                const auto list = renderer.ContentRect(w, h);
                if (!expected) return panel.right == panel.left;
                return std::abs(panel.right - panel.left - expected * scale) < 0.5f &&
                    list.right - list.left >= ui::kListMinWidthDip * scale - 0.5f &&
                    renderer.HitTest(vm, D2D1::RectF(0, 0, w, h), panel.left, 240 * scale).region ==
                        ui::HitTestResult::DetailsResize;
            };
            splitter_pass &= Check(resize(1200, 630) && resize(930, 630) && resize(780, 608) &&
                resize(740, 0) && resize(930, 630) && resize(1200, 630) &&
                renderer.EffectiveSidebarWidth(1200 * scale) == 300 * scale &&
                state->appPrefs.terminal_panel_width == 630,
                "window resize preserves preferred width, list space and splitter hit at each DPI");
        }

        HandleLButtonDown(state.get(), state->hwnd, WM_LBUTTONDOWN, MK_LBUTTON,
            MAKELPARAM(static_cast<int>(resized.left) + 1, 240));
        HandleMouseMove(state.get(), state->hwnd, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(x + 15, 240));
        if (!state->terminalPanelResizing || state->core.terminal_panel_resize_width != 615) {
            std::printf("splitter left=%.1f current=%.1f drag=%d preview=%d client=%d scale=%.2f\n",
                resized.left, state->renderer.DetailsPanelRect(1200, 850).left, state->terminalPanelResizing,
                state->core.terminal_panel_resize_width.value_or(-1), static_cast<int>(state->compositor.Width()), state->scale);
        }
        splitter_pass &= Check(state->terminalPanelResizing && state->core.terminal_panel_resize_width == 615,
            "a second drag starts at the restored splitter and updates its preview");
        HandleCaptureChanged(state.get(), state->hwnd, WM_CAPTURECHANGED, 0, reinterpret_cast<LPARAM>(other));
        if (GetCapture() == state->hwnd) ReleaseCapture();
        splitter_pass &= Check(!state->detailsPanelResizing && !state->core.terminal_panel_resize_width &&
            state->appPrefs.terminal_panel_width == 615 && state->appPrefs.SaveDeadline(),
            "losing mouse capture commits the last displayed width");
        splitter_pass &= Check(state->appPrefs.Save(), "flush the committed width to isolated preferences");

        state->appPrefs.persist = false;
        storage::OverrideDefaultRootForTesting(L"");
        std::filesystem::remove(root / L"app.json", error);
        std::filesystem::remove(root / L"storage-locations.lock", error);
        std::filesystem::remove(root, error);
        splitter_pass &= Check(!error, "clean up isolated terminal width preferences");
        state->core.windows.Remove(other);
        DestroyWindow(other);
        if (!splitter_pass || splitter_only) {
            state->core.windows.Remove(state->hwnd);
            DestroyWindow(state->hwnd);
            state.reset();
            OleUninitialize();
            return splitter_pass ? 0 : 1;
        }
    }

    auto& surface = *layout.terminal;
    const auto rect = D2D1::RectF(0, 0, 1200, 850);
    const auto bounds = state->renderer.TerminalBodyRect(rect.right, rect.bottom);
    const auto panel = state->renderer.DetailsPanelRect(rect.right, rect.bottom);
    const auto theme = ui::MakeTheme(true, ui::HexColor(0x76BAFF));
    const auto output = std::filesystem::absolute(L".tmp/terminal-tab-lifecycle");
    std::filesystem::create_directories(output);
    const auto paint = [&](const ui::WindowViewModel& vm) {
        auto* dc = state->compositor.Dc();
        dc->BeginDraw();
        dc->Clear(theme.bg);
        state->renderer.Render(vm, rect, theme);
        return SUCCEEDED(dc->EndDraw());
    };
    auto vm = BuildVm(*state, false);
    vm.safe_mode = true;
    vm.dark = true;
    vm.terminal = &surface;
    vm.terminal_focused = true;
    const bool selection_links_pass = TerminalSelectionAndLinks(*state, surface, bounds, output);
    surface.Start(state->hwnd, L"C:\\", true, ops::TerminalShell::WindowsPowerShell, {});
    if (!Check(WaitFor([&] { return paint(vm) && static_cast<float>(surface.CursorPoint(bounds).x) > bounds.left + 10.0f; }, 12000),
        "PowerShell draws a prompt in the embedded terminal")) return 1;

    surface.ResetCaret();
    bool pass = Check(paint(vm), "render focused terminal");
    const auto cursor = surface.CursorPoint(bounds);
    const auto delay = GetCaretBlinkTime();
    const auto due = EmbeddedTerminalCaretDeadline(*state);
    std::printf("[PIXELS] caret=%ld,%ld border=%d,%d\n", cursor.x + 1, cursor.y + 4,
        static_cast<int>(panel.left + (panel.right - panel.left) * 0.5f), static_cast<int>(panel.top));
    pass &= Check(state->compositor.SaveSnapshot((output / L"caret-on.png").c_str()), "capture visible caret");
    if (delay == UINT32_MAX || !state->renderer.MotionEnabled() || ui::IsHighContrast()) {
        pass &= Check(!due, "system accessibility policy leaves a steady caret");
    } else {
        SyncUiScheduling(*state);
        pass &= Check(due && state->ui_schedule.deadline == due, "the main window schedules the next caret phase");
        pass &= Check(WaitFor([&] { return GetTickCount64() >= due; }, 2500) &&
            RunUiDeadlines(*state, GetTickCount64()) && !EmbeddedTerminalCaretDeadline(*state),
            "caret deadline invalidates once and is consumed");
        pass &= Check(paint(vm) && state->compositor.SaveSnapshot((output / L"caret-off.png").c_str()),
            "capture next caret phase");
    }

    vm.terminal_focused = state->terminalFocused = false;
    pass &= Check(paint(vm) && !EmbeddedTerminalCaretDeadline(*state) &&
        state->compositor.SaveSnapshot((output / L"unfocused.png").c_str()), "blur cancels caret scheduling");

    auto preferences = state->appPrefs.terminal_display;
    const auto fonts = ui::typography::MonospaceFamilies(state->compositor.DwriteFactory());
    pass &= Check(!fonts.empty(), "DirectWrite lists available monospaced fonts");
    if (!fonts.empty()) preferences.font_family = fonts.front();
    preferences.font_size = 20;
    SetEmbeddedTerminalPreferences(*state, preferences);
    ui::HitTestResult follow;
    follow.region = ui::HitTestResult::SettingsToggle;
    follow.index = 39;
    pass &= Check(HandleSettingsControl(*state, follow) && !state->appPrefs.terminal_display.follow_directory,
        "the settings switch disables directory following");
    preferences.follow_directory = false;
    app::AppPrefs reloaded;
    pass &= Check(reloaded.FromJson(state->appPrefs.ToJson()) &&
        reloaded.terminal_display.font_family == preferences.font_family &&
        reloaded.terminal_display.font_size == 20 && !reloaded.terminal_display.follow_directory,
        "terminal preferences survive JSON round trip");
    pass &= Check(reloaded.FromJson(LR"({"terminal_font_size":500})") &&
        reloaded.terminal_display.font_size == model::TerminalPreferences::kDefaultSize &&
        reloaded.terminal_display.follow_directory, "older or invalid settings use terminal defaults");

    pass &= Check(paint(vm) && surface.CursorPoint(bounds).x > cursor.x &&
        state->compositor.SaveSnapshot((output / L"large-font.png").c_str()),
        "changing fonts reflows the current session and updates its cell geometry");

    const auto terminal_text = [&] {
        surface.Select(bounds.left + 1, bounds.top + 1, bounds, false);
        surface.Select(bounds.right - 1, bounds.bottom - 1, bounds, true);
        return surface.SelectedText();
    };
    const auto contains = [&](std::wstring_view text) { return terminal_text().find(text) != std::wstring::npos; };
    const auto followed = [&] { return contains(L"PS C:\\Windows>"); };
    const auto navigate = [&](const wchar_t* path) {
        tab->current_path = path;
        TickEmbeddedTerminal(*state, GetTickCount64(), false);
    };
    navigate(L"C:\\Windows");
    pass &= Check(!WaitFor(followed, 350), "PowerShell keeps its directory with following disabled");
    pass &= Check(HandleSettingsControl(*state, follow) && state->appPrefs.terminal_display.follow_directory,
        "the settings switch enables directory following again");
    navigate(L"C:\\Windows");
    pass &= Check(WaitFor(followed, 4000), "the same PowerShell session follows the selected directory");

    auto settings = vm;
    settings.terminal = nullptr;
    settings.dark = true;
    settings.settings_open = true;
    settings.settings_page = 9;
    settings.settings_terminal_display = preferences;
    using H = ui::HitTestResult;
    const auto controls = state->renderer.SettingsControls(settings, rect);
    for (const int index : {4, 5, 39}) {
        const H::Region region = index == 39 ? H::SettingsToggle : H::SettingsDropdown;
        const auto control = std::find_if(controls.begin(), controls.end(),
            [&](const H& target) { return target.region == region && target.index == index; });
        if (control == controls.end()) { pass &= Check(false, "terminal setting is keyboard accessible"); continue; }
        const auto& r = control->control_bounds;
        const auto hit = state->renderer.HitTest(settings, rect, (r.left + r.right) / 2, (r.top + r.bottom) / 2);
        pass &= Check(hit.region == region && hit.index == index, "terminal setting shares mouse and keyboard geometry");
    }
    const bool entered_settings = paint(settings);
    const auto settings_settled = GetTickCount64() + 300;
    WaitFor([&] { return GetTickCount64() >= settings_settled; }, 500);
    pass &= Check(entered_settings && paint(settings) &&
        state->compositor.SaveSnapshot((output / L"terminal-settings.png").c_str()),
        "render terminal settings after the page transition");

    surface.Configure(model::TerminalPreferences{});
    paint(vm);
    pass &= Check(WaitFor([&] { return !surface.HasForegroundTask() && followed(); }, 2500),
        "PowerShell is idle before testing lifecycle");
    const auto original_id = surface.NotificationId();
    surface.Paste(L"sleep -Milliseconds 1800; echo ('PULSE_'+'FINISHED')");
    surface.Character(L'\r', false);
    pass &= Check(surface.HasForegroundTask(), "submitting a PowerShell command marks the session busy");
    navigate(L"C:\\Windows\\System32");
    navigate(L"C:\\Users");
    navigate(L"C:\\ProgramData");
    pass &= Check(!WaitFor([&] { return contains(L"PS C:\\ProgramData>"); }, 350),
        "directory changes wait while the terminal command is running");

    auto& other = state->window_tabs.NewTab(L"C:\\Windows\\System32");
    BindCurrentLayout(*state);
    pass &= Check(!state->showTerminalPanel && !BuildVm(*state, false).terminal &&
        !state->terminalFocused && surface.NotificationId() == original_id,
        "switching tabs hides the original terminal without ending its session");
    ToggleEmbeddedTerminal(*state);
    const auto other_id = other.terminal ? other.terminal->NotificationId() : 0;
    pass &= Check(state->showTerminalPanel && other_id && other_id != original_id,
        "opening a terminal in another tab starts an independent session");
    ToggleEmbeddedTerminal(*state);
    pass &= Check(!state->showTerminalPanel && other.terminal && other.terminal->NotificationId() == other_id,
        "toolbar toggle hides a session while keeping its process");
    ToggleEmbeddedTerminal(*state);
    pass &= Check(state->showTerminalPanel && other.terminal && other.terminal->NotificationId() == other_id,
        "toolbar reopens the same session");

    pass &= Check(WaitFor([&] { return contains(L"PULSE_FINISHED") && contains(L"PS C:\\ProgramData>"); }, 8000),
        "while another tab is active, the original task finishes and applies its final path");
    const auto transcript = terminal_text();
    const std::wstring final_prompt = L"PS C:\\ProgramData>";
    const auto final_position = transcript.find(final_prompt);
    pass &= Check(final_position != std::wstring::npos &&
        transcript.find(final_prompt, final_position + final_prompt.size()) == std::wstring::npos &&
        transcript.find(L"PS C:\\Users>") == std::wstring::npos &&
        transcript.find(L"PS C:\\Windows\\System32>") == std::wstring::npos,
        "only the final requested directory reaches the original shell");

    state->window_tabs.SwitchTab(0);
    BindCurrentLayout(*state);
    state->renderer.SnapTerminalPanel();
    pass &= Check(state->showTerminalPanel && BuildVm(*state, false).terminal == &surface &&
        surface.NotificationId() == original_id && contains(L"PULSE_FINISHED"),
        "returning to a tab restores its session and output");
    const auto close = state->renderer.TerminalCloseRect(rect.right, rect.bottom);
    const LPARAM click = MAKELPARAM(static_cast<int>((close.left + close.right) / 2),
        static_cast<int>((close.top + close.bottom) / 2));
    auto ended = layout.terminal;
    LRESULT result = 0;
    HandleEmbeddedTerminalMessage(*state, WM_LBUTTONDOWN, 0, click, result);
    HandleEmbeddedTerminalMessage(*state, WM_LBUTTONUP, 0, click, result);
    pass &= Check(!state->showTerminalPanel && !layout.terminal && !ended->NotificationId(),
        "the terminal close button destroys only its current session");
    ToggleEmbeddedTerminal(*state);
    pass &= Check(layout.terminal && layout.terminal->NotificationId() &&
        layout.terminal->NotificationId() != original_id, "reopening after close starts a new session");
    state->window_tabs.before_close = [](app::LayoutTab& closing) { StopEmbeddedTerminal(closing); };
    state->window_tabs.confirm_close = [&](const app::LayoutTab& closing) { return ConfirmEndEmbeddedTerminal(*state, closing); };
    const auto other_terminal = other.terminal;
    other_terminal->Start(state->hwnd, L"C:\\", true, ops::TerminalShell::CommandPrompt, {});
    pass &= Check(WaitFor([&] { return ui::TerminalScrollbackTest::PromptSeen(*other_terminal); }, 3500) &&
        !other_terminal->HasForegroundTask(), "idle cmd does not require confirmation");
    other_terminal->Paste(L"powershell.exe -NoLogo -NoProfile -Command \"Start-Sleep -Seconds 20\"");
    other_terminal->Character(L'\r', false);
    const auto close_busy_tab = [&](bool confirm) {
        std::atomic_bool finished = false;
        bool prompted = false;
        std::jthread input([&] {
            WaitFor([&] {
                if (finished) return true;
                const HWND dialog = FindWindowW(L"PulseConfirmWindow", nullptr);
                if (!dialog || GetWindow(dialog, GW_OWNER) != state->hwnd || !IsWindowVisible(dialog)) return false;
                prompted = true;
                if (confirm) PostMessageW(dialog, WM_KEYDOWN, VK_TAB, 1);
                return PostMessageW(dialog, WM_KEYDOWN, VK_RETURN, 1) != FALSE;
            }, 4500);
        });
        const bool closed = state->window_tabs.CloseTab(1);
        finished = true;
        input.join();
        return prompted && closed == confirm;
    };
    pass &= Check(WaitFor([&] { return ui::TerminalScrollbackTest::HasChildProcess(*other_terminal); }, 5000) &&
        other_terminal->HasForegroundTask() && close_busy_tab(false) && other.terminal == other_terminal &&
        other_terminal->HasForegroundTask(),
        "canceling tab close preserves its terminal session");
    pass &= Check(state->window_tabs.items.size() == 2 && close_busy_tab(true) && !other_terminal->NotificationId() && layout.terminal,
        "confirming tab close ends the busy hidden terminal and keeps the active session");

    vm.terminal = layout.terminal.get();
    state->renderer.SnapTerminalPanel();
    const auto settle_hover = [&] { return WaitFor([&] { return paint(vm) && !state->renderer.SurfaceAnimating(); }, 750); };
    const bool animate_hover = state->renderer.MotionEnabled() && !ui::IsHighContrast();
    pass &= Check(settle_hover(), "terminal is at rest before hover");
    vm.hover_region = static_cast<int>(ui::HitTestResult::TerminalClose);
    pass &= Check(paint(vm) && state->renderer.SurfaceAnimating() == animate_hover,
        "terminal close hover follows the system animation policy");
    vm.hover_region = static_cast<int>(ui::HitTestResult::DetailsResize);
    pass &= Check(paint(vm) && state->renderer.SurfaceAnimating() == animate_hover && settle_hover(),
        "rapid hover change redirects the terminal close and splitter highlights");
    vm.hover_region = 0;
    pass &= Check(paint(vm) && state->renderer.SurfaceAnimating() == animate_hover && settle_hover(),
        "leaving the terminal splitter settles and stops requesting frames");

    StopEmbeddedTerminal(layout);
    StopUiScheduling(*state);
    state->core.windows.Remove(state->hwnd);
    DestroyWindow(state->hwnd);
    state->hwnd = nullptr;
    state.reset();
    OleUninitialize();
    return pass && scrollback_pass && selection_links_pass ? 0 : 1;
}

