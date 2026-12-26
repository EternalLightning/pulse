// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/preview_handler_pan.h"
#include "../common/windows_compat.h"
#include <cstdio>

namespace pulse::ui {

struct PreviewHandlerPanTest {
    struct HookProbe {
        HANDLE entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE start = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE synced = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE resume = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::atomic<unsigned> installs{0}, removals{0}, syncs{0};
        std::atomic<bool> live{false};
        std::atomic<bool> release_consumed{false}, retained{false};
        std::function<void(unsigned)> on_sync;
        bool pause_first = false;

        ~HookProbe() {
            for (HANDLE event : {entered, start, synced, resume}) if (event) CloseHandle(event);
        }

        bool WaitForSync(unsigned count) const {
            const auto deadline = GetTickCount64() + 2000;
            while (syncs.load() < count) {
                const auto now = GetTickCount64();
                if (now >= deadline || WaitForSingleObject(synced,
                    static_cast<DWORD>(deadline - now)) != WAIT_OBJECT_0) return false;
            }
            return true;
        }
    };

    static std::shared_ptr<HookProbe> PrepareThread(bool pause_first = false) {
        auto probe = std::make_shared<HookProbe>();
        probe->pause_first = pause_first;
        auto hooks = std::make_shared<PreviewHandlerPan::InputTestHooks>();
        hooks->before_start = [probe] {
            SetEvent(probe->entered);
            WaitForSingleObject(probe->start, 5000);
        };
        hooks->install = [probe] {
            ++probe->installs;
            return reinterpret_cast<HHOOK>(static_cast<UINT_PTR>(1));
        };
        hooks->uninstall = [probe](HHOOK) { ++probe->removals; };
        hooks->after_sync = [probe](bool live) {
            probe->live = live;
            const unsigned count = ++probe->syncs;
            SetEvent(probe->synced);
            if (probe->pause_first && count == 1) WaitForSingleObject(probe->resume, 5000);
            if (probe->on_sync) probe->on_sync(count);
        };
        PreviewHandlerPan::test_hooks_ = std::move(hooks);
        return probe;
    }

    template <typename Check>
    static void RunThreadLifecycle(Check check) {
        // Off-screen test HWNDs and hook substitutes never receive desktop input.
        HWND visible = CreateWindowExW(WS_EX_NOACTIVATE, L"PulsePreviewPanTest", L"", WS_POPUP | WS_VISIBLE,
            -32000, -32000, 100, 100, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        check(visible && IsWindowVisible(visible), "create off-screen visible preview for input-thread lifecycle");
        if (!visible) return;
        const auto finish = [&](std::unique_ptr<PreviewHandlerPan>& pan,
                                const std::shared_ptr<PreviewHandlerPan::InputState>& input,
                                const std::shared_ptr<HookProbe>& probe) {
            pan.reset();
            SetEvent(probe->start);
            SetEvent(probe->resume);
            check(input && input->thread && WaitForSingleObject(input->thread, 2000) == WAIT_OBJECT_0,
                "input thread exits and releases its substitute hook");
            PreviewHandlerPan::test_hooks_.reset();
        };
        {
            auto probe = PrepareThread();
            auto pan = std::make_unique<PreviewHandlerPan>();
            pan->Enable(visible);
            auto input = pan->input_;
            const bool starting = input && WaitForSingleObject(probe->entered, 2000) == WAIT_OBJECT_0;
            check(starting && !input->thread_id, "Enable starts a real thread before publishing its message queue");
            if (starting) {
                pan->Disable();
                ShowWindow(visible, SW_HIDE);
                SetEvent(probe->start);
                check(probe->WaitForSync(1) && probe->installs == 0 && !probe->live,
                    "hiding before input-thread startup never installs a hook");
                ShowWindow(visible, SW_SHOWNOACTIVATE);
                pan->Enable(visible);
                check(probe->WaitForSync(2) && probe->installs == 1 && probe->live,
                    "showing the preview after startup installs its hook once");
                pan->Disable();
                ShowWindow(visible, SW_HIDE);
                check(probe->WaitForSync(3) && probe->removals == 1 && !probe->live,
                    "hiding a started preview removes its hook");
            }
            finish(pan, input, probe);
        }
        {
            ShowWindow(visible, SW_SHOWNOACTIVATE);
            auto probe = PrepareThread(true);
            auto pan = std::make_unique<PreviewHandlerPan>();
            pan->Enable(visible);
            auto input = pan->input_;
            const bool starting = input && WaitForSingleObject(probe->entered, 2000) == WAIT_OBJECT_0;
            if (starting) {
                pan->Disable();
                pan->Enable(visible);
                SetEvent(probe->start);
                check(probe->WaitForSync(1) && probe->installs == 1 && probe->live,
                    "rapid startup hide-show honors the latest visible intent");
                pan->Disable();
                pan->Enable(visible);
                pan->Disable();
                ShowWindow(visible, SW_HIDE);
                SetEvent(probe->resume);
                check(probe->WaitForSync(4) && probe->installs == 1 && probe->removals == 1 && !probe->live,
                    "queued stale enable commands cannot reinstall a hidden preview hook");
            } else check(false, "start rapid-switch input thread");
            finish(pan, input, probe);
        }
        {
            ShowWindow(visible, SW_SHOWNOACTIVATE);
            auto probe = PrepareThread();
            auto pan = std::make_unique<PreviewHandlerPan>();
            pan->Enable(visible);
            auto input = pan->input_;
            const bool starting = input && WaitForSingleObject(probe->entered, 2000) == WAIT_OBJECT_0;
            check(starting, "start destruction-boundary input thread");
            finish(pan, input, probe);
            check(probe->installs == 0 && probe->removals == 0 && !probe->live,
                "destruction before input-thread startup never installs a hook");
        }
        DestroyWindow(visible);
    }

    template <typename Check>
    static void RunPendingRelease(Check check) {
        for (const bool stopping : {false, true}) {
            auto probe = PrepareThread();
            auto input = std::make_shared<PreviewHandlerPan::InputState>();
            input->test_hooks = PreviewHandlerPan::test_hooks_;
            input->suppress_left_up = true;
            input->stop = stopping;
            probe->on_sync = [input_raw = input.get(), probe_raw = probe.get()](unsigned count) {
                if (count != 1) return;
                probe_raw->retained = probe_raw->live.load();
                probe_raw->release_consumed = PreviewHandlerPan::ConsumeMouse(*input_raw, WM_LBUTTONUP, POINT{});
            };
            auto* argument = new std::shared_ptr<PreviewHandlerPan::InputState>(input);
            input->thread = CreateThread(nullptr, 0, PreviewHandlerPan::InputMain, argument, 0, nullptr);
            if (!input->thread) {
                delete argument;
                check(false, "start pending-release input thread");
                continue;
            }
            SetEvent(probe->start);
            if (!stopping) {
                const bool synced = probe->WaitForSync(2);
                check(synced && probe->retained && probe->release_consumed && !probe->live && probe->removals == 1,
                    "hidden preview retains hook until drag release then removes it");
                input->stop = true;
                PostThreadMessageW(input->thread_id, WM_NULL, 0, 0);
            }
            const bool exited = WaitForSingleObject(input->thread, 2000) == WAIT_OBJECT_0;
            check(exited && probe->retained && probe->release_consumed && probe->removals == 1,
                stopping ? "destroyed preview consumes pending release and input thread exits"
                         : "hidden preview input thread exits after pending release");
            PreviewHandlerPan::test_hooks_.reset();
        }
    }

    struct NativeCanvas { int clicks = 0, cancellations = 0; bool pressed = false; };
    static LRESULT CALLBACK CanvasProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* canvas = reinterpret_cast<NativeCanvas*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (canvas) {
            if (msg == WM_LBUTTONDOWN) { canvas->pressed = true; SetCapture(hwnd); return 0; }
            if (msg == WM_LBUTTONUP) {
                if (canvas->pressed) ++canvas->clicks;
                canvas->pressed = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
            if (msg == WM_CANCELMODE) {
                ++canvas->cancellations;
                canvas->pressed = false;
                if (GetCapture() == hwnd) ReleaseCapture();
                return 0;
            }
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    static int Run() {
        int failures = 0;
        auto check = [&](bool ok, const char* name) {
            std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", name);
            if (!ok) ++failures;
        };
        WNDCLASSW wc{};
        wc.lpfnWndProc = CanvasProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"PulsePreviewPanTest";
        RegisterClassW(&wc);
        HWND host = CreateWindowW(wc.lpszClassName, L"", WS_POPUP,
            0, 0, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
        HWND child = CreateWindowW(wc.lpszClassName, L"", WS_CHILD | WS_HSCROLL | WS_VSCROLL,
            0, 0, 200, 200, host, nullptr, wc.hInstance, nullptr);
        if (!host || !child) {
            check(false, "create test host and provider HWNDs");
            if (host) DestroyWindow(host);
            return failures;
        }

        PreviewHandlerPan pan;
        pan.host_ = host;
        pan.input_ = std::make_shared<PreviewHandlerPan::InputState>();
        auto& input = *pan.input_;
        input.host = host;
        input.generation = 1;
        input.active = true;
        input.suppress_left_up = true;
        SCROLLINFO info{sizeof(info), SIF_RANGE | SIF_PAGE | SIF_POS, 0, 1000, 100, 500, 0};
        SetScrollInfo(child, SB_HORZ, &info, FALSE);
        SetScrollInfo(child, SB_VERT, &info, FALSE);
        POINT content_point{50, 50};
        ClientToScreen(child, &content_point);
        check(PreviewHandlerPan::CanGrabContent(host, child, content_point),
            "left grab starts inside document content");
        RECT child_client{};
        GetClientRect(child, &child_client);
        POINT scrollbar_point{child_client.right + 1, 50};
        ClientToScreen(child, &scrollbar_point);
        check(!PreviewHandlerPan::CanGrabContent(host, child, scrollbar_point),
            "native scrollbars retain left-button interaction");
        RECT viewport{};
        GetClientRect(host, &viewport);
        const int width = compat::SystemMetricsForDpi(SM_CXVSCROLL, compat::WindowDpi(host));
        HWND surface = CreateWindowW(wc.lpszClassName, L"", WS_CHILD,
            0, 0, viewport.right, viewport.bottom, host, nullptr, wc.hInstance, nullptr);
        POINT track{viewport.right - width, viewport.bottom / 2};
        ClientToScreen(host, &track);
        check(surface && !PreviewHandlerPan::CanGrabContent(host, surface, track),
            "provider-drawn vertical scrollbar keeps the press at its inner edge");
        --track.x;
        check(PreviewHandlerPan::CanGrabContent(host, surface, track),
            "document immediately beside the scrollbar remains draggable");
        DestroyWindow(surface);
        HWND button = CreateWindowW(L"BUTTON", L"Action", WS_CHILD,
            0, 0, 80, 24, child, nullptr, wc.hInstance, nullptr);
        POINT button_point{10, 10};
        ClientToScreen(button, &button_point);
        check(button && !PreviewHandlerPan::CanGrabContent(host, button, button_point),
            "preview buttons retain left-button interaction");
        DestroyWindow(button);
        check(!PreviewHandlerPan::CanGrabContent(host, GetDesktopWindow(), content_point),
            "left grabs outside the preview are not intercepted");
        NativeCanvas canvas;
        SetWindowLongPtrW(child, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&canvas));
        input.active = false;
        input.suppress_left_up = false;
        const POINT click{50, 50};
        PreviewHandlerPan::TrackPress(input, host, child, click);
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(50, 50));
        check(!PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEMOVE, POINT{51, 51}) &&
              !input.active && GetCapture() == child,
            "minor pointer jitter remains a native click without taking capture");
        const bool swallowed_click = PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, POINT{51, 51});
        if (!swallowed_click) SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(51, 51));
        check(!swallowed_click && canvas.clicks == 1 && !pan.dragging_,
            "custom PDF-style page button receives a complete native click");
        PreviewHandlerPan::TrackPress(input, host, child, click);
        SendMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(50, 50));
        PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEMOVE,
            POINT{50 + GetSystemMetrics(SM_CXDRAG) + 20, 50});
        check(input.active && input.suppress_left_up,
            "crossing the system drag threshold starts panning");
        MSG message{};
        if (PeekMessageW(&message, child, WM_CANCELMODE, WM_CANCELMODE, PM_REMOVE))
            DispatchMessageW(&message);
        check(canvas.cancellations == 1 && !canvas.pressed,
            "taking over a drag cancels the provider's original press");
        if (PeekMessageW(&message, host, PreviewHandlerPan::kBegin, PreviewHandlerPan::kBegin, PM_REMOVE))
            pan.HandleMessage(message.message, message.wParam, message.lParam);
        check(pan.dragging_ && GetCapture() == host,
            "threshold-triggered drag captures host using original content target");
        const bool swallowed_drag = PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, click);
        if (!swallowed_drag) SendMessageW(child, WM_LBUTTONUP, 0, MAKELPARAM(50, 50));
        check(swallowed_drag && canvas.clicks == 1,
            "drag release never activates a PDF-style page button");
        while (PeekMessageW(&message, host, PreviewHandlerPan::kBegin, PreviewHandlerPan::kEnd, PM_REMOVE))
            pan.HandleMessage(message.message, message.wParam, message.lParam);
        check(!pan.dragging_, "drag release clears capture after threshold gesture");
        PreviewHandlerPan::TrackPress(input, host, child, click);
        pan.Disable();
        PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEMOVE, POINT{200, 200});
        check(!input.active && !input.pending,
            "hiding or switching the preview cancels an unstarted gesture");
        pan.host_ = host;
        input.host = host;

        check(PreviewHandlerPan::QueueBegin(input, host, POINT{100, 100}) &&
              !pan.dragging_ && GetCapture() != host &&
              PeekMessageW(&message, host, PreviewHandlerPan::kBegin,
                  PreviewHandlerPan::kBegin, PM_REMOVE) && message.wParam == input.generation,
            "pan takeover is queued asynchronously after drag detection");
        pan.Begin(child, POINT{100, 100});
        check(pan.dragging_ && GetCapture() == host, "left grab captures host");
        check(pan.horizontal_.thumb && pan.vertical_.thumb, "both native scroll axes discovered");

        const bool consumed_move = PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEMOVE, POINT{130, 70});
        check(!consumed_move && pan.horizontal_.position == 500,
            "hook preserves pointer motion and does not synchronously scroll");
        const bool got_move = PeekMessageW(&message, host, PreviewHandlerPan::kMove,
            PreviewHandlerPan::kMove, PM_REMOVE) != FALSE;
        check(got_move, "hook posts move to preview worker");
        if (got_move) pan.HandleMessage(message.message, message.wParam, message.lParam);
        check(pan.horizontal_.position < 500 && pan.vertical_.position > 500,
            "worker moves content with the hand on both axes");
        check(!PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEWHEEL, POINT{}) &&
              !PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEHWHEEL, POINT{}),
            "native wheel browsing passes through during grab");
        check(!PreviewHandlerPan::ConsumeMouse(input, WM_MBUTTONDOWN, POINT{}) &&
              !PreviewHandlerPan::ConsumeMouse(input, WM_MBUTTONUP, POINT{}) && input.active,
            "middle button neither pans nor cancels an active left grab");
        const double still = pan.vertical_.position;
        pan.HandleMessage(WM_TIMER, PreviewHandlerPan::kCaptureTimer, 0);
        check(pan.vertical_.position == still, "stationary grab has no timed scrolling");
        pan.Scroll(pan.vertical_, true, -100000, POINT{130, -99930});
        check(pan.vertical_.position == pan.vertical_.maximum, "large drag clamps at boundary");

        PreviewHandlerPan::ConsumeMouse(input, WM_MOUSEMOVE, POINT{100, 100});
        check(PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, POINT{}),
            "matching left release is consumed");
        const double released_position = pan.horizontal_.position;
        if (PeekMessageW(&message, host, PreviewHandlerPan::kMove,
                PreviewHandlerPan::kMove, PM_REMOVE))
            pan.HandleMessage(message.message, message.wParam, message.lParam);
        check(pan.horizontal_.position == released_position,
            "delayed move cannot replay scrolling after release");
        const bool got_end = PeekMessageW(&message, host, PreviewHandlerPan::kEnd,
            PreviewHandlerPan::kEnd, PM_REMOVE) != FALSE;
        if (got_end) pan.HandleMessage(message.message, message.wParam, message.lParam);
        check(got_end && !pan.dragging_ && GetCapture() != host,
            "asynchronous release ends grab and releases capture");
        pan.HandleMessage(PreviewHandlerPan::kBegin, input.generation, MAKELPARAM(100, 100));
        check(!pan.dragging_ && GetCapture() != host,
            "delayed press cannot begin a grab after release");

        input.active = true;
        input.suppress_left_up = true;
        pan.Begin(child, POINT{});
        pan.HandleMessage(WM_CANCELMODE, 0, 0);
        check(!pan.dragging_ && !input.active && GetCapture() != host,
            "cancellation clears gesture and capture");
        check(PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, POINT{}),
            "release after cancellation cannot leak to provider");
        input.suppress_left_up = true;
        const UINT old_generation = input.generation.load();
        pan.Disable();
        pan.HandleMessage(PreviewHandlerPan::kMove, old_generation, MAKELPARAM(90, 90));
        check(!pan.dragging_ && input.generation != old_generation,
            "hide invalidates queued gesture messages");
        check(PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, POINT{}),
            "release after hide cannot leak into another window");
        check(!PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONUP, POINT{}) &&
              !PreviewHandlerPan::ConsumeMouse(input, WM_LBUTTONDOWN, POINT{}),
            "unrelated left-button events pass through");

        check(!PreviewHandlerPan::ConsumeMouse(input, WM_MBUTTONDOWN, POINT{}) &&
              !PreviewHandlerPan::ConsumeMouse(input, WM_MBUTTONUP, POINT{}) && !input.active,
            "middle button cannot start preview panning");

        pan.host_ = host;
        info.nMax = 100000;
        SetScrollInfo(child, SB_VERT, &info, FALSE);
        auto fallback = pan.FindAxis(child, SB_VERT);
        check(!fallback.thumb && fallback.target == child,
            "large ranges avoid truncated native thumb positions");
        pan.Scroll(fallback, true, 48, POINT{100, 100});
        check(PeekMessageW(&message, child, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE) &&
              static_cast<SHORT>(HIWORD(message.wParam)) == WHEEL_DELTA,
            "custom-canvas vertical fallback follows drag displacement");
        pan.Scroll(fallback, false, 48, POINT{100, 100});
        check(PeekMessageW(&message, child, WM_MOUSEHWHEEL, WM_MOUSEHWHEEL, PM_REMOVE) &&
              static_cast<SHORT>(HIWORD(message.wParam)) == -WHEEL_DELTA,
            "custom-canvas horizontal fallback uses grab direction");
        check(PreviewGrabCursor(false) && PreviewGrabCursor(true) &&
              PreviewGrabCursor(false) != PreviewGrabCursor(true),
            "distinct open and closed hand cursors created");
        pan.Disable();
        RunThreadLifecycle(check);
        RunPendingRelease(check);
        DestroyWindow(host);
        return failures;
    }
};

} // namespace pulse::ui

int main() {
    return pulse::ui::PreviewHandlerPanTest::Run() == 0 ? 0 : 1;
}
