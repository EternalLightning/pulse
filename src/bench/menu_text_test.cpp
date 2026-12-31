// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/fluent_menu.h"
#include "../ui/animation_clock.h"
#include "../ui/edit_frame_scheduler.h"
#include "../ui/lumatext_renderer.h"
#include "../ui/popup_origin.h"
#include "../ui/edit_host.h"
#include "../ui/typography.h"
#include "snapshot_output.h"
#include "../common/localization.h"
#include "../app/sidebar_pin_menu.h"
#include <cstdio>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <commctrl.h>
#include <dwmapi.h>

namespace pulse::ui {
struct FluentMenuTestPeer {
#include "menu_scroll_render_cases.h"
#include "menu_pointer_cases.h"
    static bool BottomPlacement(FluentMenu& menu, std::vector<FluentMenuItem> rows, bool oversized) {
        menu.model_.SetItems(std::move(rows));
        menu.model_.Layout(menu.compositor_->DwriteFactory(), menu.scale_);
        MONITORINFO info{sizeof(info)};
        if (!GetMonitorInfoW(MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY), &info)) return false;
        const auto& work = info.rcWork;
        menu.LayoutWindow({work.left + 40, work.bottom - 120}, false);
        const int height = static_cast<int>(std::ceil(menu.BodyHeightPx()));
        return menu.base_y_ + FluentMenu::kShadowMargin + height == work.bottom &&
            (oversized ? height == work.bottom - work.top && height < menu.model_.HeightPx()
                       : height == menu.model_.HeightPx() && menu.max_visible_rows_ == 0);
    }
    static bool Begin(FluentMenu& menu, std::vector<FluentMenuItem> items) {
        menu.model_.SetItems(std::move(items));
        menu.model_.Layout(menu.compositor_->DwriteFactory(), menu.scale_);
        menu.base_x_ = 300; menu.base_y_ = 200;
        menu.popup_pt_ = {menu.base_x_, menu.base_y_};
        menu.open_ = true; menu.animating_out_ = false; menu.result_ = 0;
        menu.motion_override_ = 1;
        menu.hover_row_ = -1; menu.hover_swatch_ = -1;
        menu.anim_start_ = AnimationTimeMs();
        if (!menu.Render()) return false;
        SetWindowPos(menu.hwnd_, menu.topmost_ ? HWND_TOPMOST : HWND_TOP, menu.base_x_, menu.base_y_,
            menu.surf_.w, menu.surf_.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        menu.Present(64, -8);
        return true;
    }
    static void Open(FluentMenu& menu) { menu.OpenSubmenu(0); }
    static void Hover(FluentMenu& menu) { menu.UpdateHover(0); }
    static void Progress(FluentMenu& menu) { menu.Present(160, -3); }
    static bool BeginFilter(FluentMenu& menu, std::vector<FluentMenuItem> items) {
        menu.filter_fn_ = [](const auto&) { return std::vector<FluentMenuItem>{}; };
        menu.filter_query_ = L"Filter animation";
        if (!menu.EnsureFilterEdit()) return false;
        SetWindowTextW(menu.edit_, menu.filter_query_.c_str());
        return Begin(menu, std::move(items));
    }
    static HWND FilterEdit(const FluentMenu& menu) { return menu.edit_; }
    static const std::wstring& FilterQuery(const FluentMenu& menu) { return menu.filter_query_; }
    static void Scroll(FluentMenu& menu, float offset) {
        menu.scroll_y_ = offset;
        menu.PositionSubmenu();
    }
    static void PendingResult(FluentMenu& menu, int command) { menu.result_ = command; }
    static int Result(const FluentMenu& menu) { return menu.result_; }
    static void ChooseRow(FluentMenu& menu, int row) {
        const int margin = FluentMenu::kShadowMargin;
        POINT point{margin + 40,
            static_cast<LONG>(margin + menu.FilterHeaderPx() +
                menu.model_.RowTopPx(row) + menu.model_.RowHeightPx() * 0.5f)};
        SendMessageW(menu.hwnd_, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
    }
    static void MoveToRow(FluentMenu& menu, int row) {
        POINT point{FluentMenu::kShadowMargin + 40,
            static_cast<LONG>(FluentMenu::kShadowMargin + menu.FilterHeaderPx() +
                menu.model_.RowTopPx(row) + menu.model_.RowHeightPx() * 0.5f)};
        // Exercise dwell scheduling without registering leave tracking against
        // the user's real cursor outside this isolated popup.
        menu.OnMouse(point, false);
    }
    static void ChooseSubRow(FluentMenu& menu, int row, int depth = 0) {
        const int margin = FluentMenu::kShadowMargin;
        POINT point{margin + 40,
            static_cast<LONG>(margin + menu.flyouts_[depth]->model.RowTopPx(row) +
                menu.flyouts_[depth]->model.RowHeightPx() * 0.5f - menu.flyouts_[depth]->scroll_y)};
        SendMessageW(menu.flyouts_[depth]->hwnd, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
    }
    static float FlyoutScroll(const FluentMenu& menu, int depth) { return menu.flyouts_[depth]->scroll_y; }
    static bool ScrollPending(const FluentMenu& menu, int depth = -1) {
        return depth < 0 ? menu.scroll_motion_.Pending() : menu.flyouts_[depth]->scroll_motion.Pending();
    }
    static void ScrollFrame(FluentMenu& menu, uint64_t now) { menu.TickScroll(now); }
    static float RowHeight(const FluentMenu& menu) { return menu.model_.RowHeightPx(); }
    static int ChooseTopVisible(FluentMenu& menu) {
        const float y = menu.model_.RowHeightPx() * 0.5f;
        const auto* item = menu.model_.At(menu.model_.HitTestRow(y + menu.scroll_y_));
        const int command = item ? item->command : 0;
        const POINT point{FluentMenu::kShadowMargin + 40,
            static_cast<LONG>(FluentMenu::kShadowMargin + menu.FilterHeaderPx() + y)};
        SendMessageW(menu.hwnd_, WM_LBUTTONDOWN, 0, MAKELPARAM(point.x, point.y));
        SendMessageW(menu.hwnd_, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
        return command;
    }
    static int Depth(const FluentMenu& menu) { return menu.open_flyouts_; }
    static void Key(FluentMenu& menu, WPARAM key) { menu.HandleMenuKey(key); }
    static int FlyoutHover(const FluentMenu& menu, int depth) { return menu.flyouts_[depth]->hover; }
    static void MoveSubRow(FluentMenu& menu, int row, int depth) {
        const auto& flyout = *menu.flyouts_[depth];
        POINT point{FluentMenu::kShadowMargin + 40,
            static_cast<LONG>(FluentMenu::kShadowMargin + flyout.model.RowTopPx(row) +
                flyout.model.RowHeightPx() * 0.5f - flyout.scroll_y)};
        menu.OnSubMouse(point, false, depth);
    }
    static void ExpireDwell(FluentMenu& menu) {
        if (menu.sub_pending_row_ < 0) return;
        const int row = menu.sub_pending_row_, depth = menu.sub_pending_depth_;
        menu.sub_pending_row_ = -1;
        menu.OpenSubmenu(row, depth);
    }
    static bool CardsInWorkArea(const FluentMenu& menu) {
        for (int depth = 0; depth < menu.open_flyouts_; ++depth) {
            const auto& flyout = *menu.flyouts_[depth];
            MONITORINFO info{sizeof(info)};
            GetMonitorInfoW(MonitorFromWindow(flyout.hwnd, MONITOR_DEFAULTTONEAREST), &info);
            if (flyout.x + FluentMenu::kShadowMargin < info.rcWork.left ||
                flyout.y + FluentMenu::kShadowMargin < info.rcWork.top ||
                flyout.x + FluentMenu::kShadowMargin + flyout.model.WidthPx() > info.rcWork.right ||
                flyout.y + FluentMenu::kShadowMargin + flyout.body_height > info.rcWork.bottom) return false;
        }
        return true;
    }
    static void PlaceNearBottomRight(FluentMenu& menu) {
        MONITORINFO info{sizeof(info)};
        GetMonitorInfoW(MonitorFromWindow(menu.hwnd_, MONITOR_DEFAULTTONEAREST), &info);
        menu.base_x_ = info.rcWork.right - menu.model_.WidthPx() - FluentMenu::kShadowMargin;
        menu.base_y_ = info.rcWork.bottom - menu.model_.HeightPx() - FluentMenu::kShadowMargin;
        menu.Present(255, 0);
    }
    static HWND FlyoutWindow(const FluentMenu& menu, int depth) { return menu.flyouts_[depth]->hwnd; }
    static RECT Bounds(const FluentMenu& menu) {
        RECT bounds{};
        GetWindowRect(menu.hwnd_, &bounds);
        for (int depth = 0; depth < menu.open_flyouts_; ++depth) {
            RECT child{};
            GetWindowRect(menu.flyouts_[depth]->hwnd, &child);
            UnionRect(&bounds, &bounds, &child);
        }
        return bounds;
    }
    static BYTE Alpha(const FluentMenu& menu) { return menu.present_alpha_; }
    static uint64_t PresentCount(const FluentMenu& menu) { return menu.present_count_; }
    static void FullyVisible(FluentMenu& menu) { menu.Present(255, 0); }
    static bool Acrylic(const FluentMenu& menu, bool submenu = false) {
        const auto& surface = submenu ? menu.flyouts_[0]->surface : menu.surf_;
        return surface.backdrop.Active();
    }
    static bool DesktopSample(const FluentMenu& menu) { return menu.backdrop_source_.Bitmap() != nullptr; }
    static bool CroppedSample(const FluentMenu& menu, float scale) {
        const RECT bounds = menu.backdrop_source_.Bounds();
        const int margin = static_cast<int>(std::ceil(16.0f * scale * 2.0f));
        const int growth_pad = static_cast<int>(std::ceil(120.0f * scale));
        return bounds.right - bounds.left <= menu.surf_.w + (margin + growth_pad) * 2 + 2 &&
            bounds.bottom - bounds.top <= menu.surf_.h + (margin + growth_pad) * 2 + 2;
    }
    static ID2D1Bitmap1* DesktopBitmap(const FluentMenu& menu) { return menu.backdrop_source_.Bitmap(); }
    static bool SampleShowsThrough(const FluentMenu& menu) {
        const auto& s = menu.surf_;
        const auto* pixels = static_cast<const DWORD*>(s.bits);
        const int y = s.h - FluentMenu::kShadowMargin - 4;
        return pixels && pixels[y * s.w + FluentMenu::kShadowMargin + 15] !=
            pixels[y * s.w + s.w - FluentMenu::kShadowMargin - 15];
    }
    static int Offset(const FluentMenu& menu) { return menu.present_offset_; }
    static int SubY(const FluentMenu& menu) { return menu.flyouts_[0]->y; }
    static HWND Window(const FluentMenu& menu) { return menu.hwnd_; }
    static HWND SubWindow(const FluentMenu& menu) { return menu.flyouts_.empty() ? nullptr : menu.flyouts_[0]->hwnd; }
    static bool SubOpen(const FluentMenu& menu) { return menu.open_flyouts_ > 0 && menu.flyouts_[0]->parent_row == 0 && IsWindowVisible(menu.flyouts_[0]->hwnd); }
    static bool Hidden(const FluentMenu& menu) { return !menu.open_ && !menu.animating_out_ &&
        !IsWindowVisible(menu.hwnd_) && menu.open_flyouts_ == 0; }
    static bool HasChildren(const FluentMenu& menu, int count) { return menu.flyouts_[0]->model.Count() == count; }
    static void ChooseTrailing(FluentMenu& menu, int row) {
        const POINT point{static_cast<LONG>(FluentMenu::kShadowMargin + menu.model_.WidthPx() - 20),
            static_cast<LONG>(FluentMenu::kShadowMargin + menu.FilterHeaderPx() +
                menu.model_.RowTopPx(row) + menu.model_.RowHeightPx() * 0.5f - menu.scroll_y_)};
        SendMessageW(menu.hwnd_, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
    }
    static void HoverRow(FluentMenu& menu, int row) { menu.UpdateHover(row); }
    static void Enter(FluentMenu& menu) { menu.HandleFilterKey(WM_KEYDOWN, VK_RETURN); }
    static float ScrollOffset(const FluentMenu& menu) { return menu.scroll_y_; }
    static int Count(const FluentMenu& menu) { return menu.model_.Count(); }
    static int CommandAt(const FluentMenu& menu, int row) { return menu.model_.At(row)->command; }
    static int HoverRow(const FluentMenu& menu) { return menu.hover_row_; }
    static auto AnimationStart(const FluentMenu& menu) { return menu.anim_start_; }
    static void FinishAnimation(FluentMenu& menu) {
        menu.anim_start_ = AnimationTimeMs() - 1000;
        menu.Present(255, 0);
    }
    static bool Closing(const FluentMenu& menu) { return menu.animating_out_; }
    static void Motion(FluentMenu& menu, bool enabled) { menu.motion_override_ = enabled ? 1 : 0; }
    static void Step(FluentMenu& menu, uint64_t elapsed) {
        menu.anim_start_ = AnimationTimeMs() - elapsed;
        menu.TickAnimation();
    }
    static void Close(FluentMenu& menu) { menu.BeginDismiss(); }
    static void Retract(FluentMenu& menu, bool enabled) { menu.retract_on_dismiss_ = enabled; }
    static bool Retracts(const FluentMenu& menu) { return menu.retract_on_dismiss_; }
    static bool Snapshot(FluentMenu& menu, const std::filesystem::path& path,
                         const std::vector<FluentMenuItem>& items) {
        if (!bench::StreamSnapshots()) return menu.SaveDebugSnapshot(path.c_str(), items, 1);
        menu.model_.SetItems(items);
        menu.model_.Layout(menu.compositor_->DwriteFactory(), menu.scale_, menu.dropdown_
            ? static_cast<float>(menu.dropdown_rect_.right - menu.dropdown_rect_.left)
            : menu.filter_min_width_ * menu.scale_, menu.compositor_);
        menu.hover_row_ = 1;
        menu.snapshot_ = true;
        const bool rendered = menu.Render();
        menu.snapshot_ = false;
        return rendered && bench::EmitSnapshot(path, menu.surf_.w, menu.surf_.h,
            menu.surf_.w * 4, static_cast<BYTE*>(menu.surf_.bits));
    }
};
}

namespace {
int failures = 0;
void Check(bool ok, const char* label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) ++failures;
}
bool ForegroundBelongsToAnotherProcess() {
    DWORD process = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &process);
    // The user can switch external windows while this test is running.
    return process != GetCurrentProcessId();
}
constexpr UINT kObserveToggleSubmenu = WM_APP + 93;
constexpr UINT_PTR kToggleTimeout = 93;
struct ToggleProbe {
    pulse::ui::FluentMenu* menu = nullptr;
    int owner_presses = 0;
    bool saw_submenu = false;
    bool timed_out = false;
};
constexpr UINT kHistoryInteraction = WM_APP + 94;
struct HistoryProbe {
    pulse::ui::FluentMenu* menu = nullptr;
    std::function<void()> interact;
    bool timed_out = false;
};
constexpr UINT_PTR kAnimationProbeTimer = 95;
struct AnimationProbe {
    pulse::ui::FluentMenu* menu = nullptr;
    int stage = 0;
    uint64_t settled_presents = 0;
};
constexpr UINT kAnimationBurstMessage = WM_APP + 96;
struct AnimationBurstProbe {
    pulse::ui::FluentMenu* menu;
    BYTE first_alpha = 0;
    int handled = 0;
};
LRESULT CALLBACK AnimationBurstOwnerProc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                         UINT_PTR, DWORD_PTR data) {
    auto& probe = *reinterpret_cast<AnimationBurstProbe*>(data);
    if (message == kAnimationBurstMessage) {
        using Peer = pulse::ui::FluentMenuTestPeer;
        if (!probe.handled) probe.first_alpha = Peer::Alpha(*probe.menu);
        Sleep(4); // Simulate a burst of ordinary async owner completions.
        if (++probe.handled == 32) {
            Check(Peer::Alpha(*probe.menu) > probe.first_alpha,
                "entry animation advances while queued owner completions are still draining");
            probe.menu->RequestDismiss();
        }
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}
LRESULT CALLBACK AnimationOwnerProc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                    UINT_PTR, DWORD_PTR data) {
    auto& probe = *reinterpret_cast<AnimationProbe*>(data);
    using Peer = pulse::ui::FluentMenuTestPeer;
    if (message == WM_TIMER && wp == kAnimationProbeTimer) {
        KillTimer(window, kAnimationProbeTimer);
        if (probe.stage == 0) {
            Check(Peer::PresentCount(*probe.menu) > 1 && Peer::Alpha(*probe.menu) < 255,
                "real modal loop presents intermediate entry animation frames");
            SetTimer(window, kAnimationProbeTimer, 180, nullptr);
        } else if (probe.stage == 1) {
            Check(Peer::Alpha(*probe.menu) == 255 && Peer::Offset(*probe.menu) == 0,
                "entry animation settles at full opacity and its final position");
            probe.settled_presents = Peer::PresentCount(*probe.menu);
            SetTimer(window, kAnimationProbeTimer, 300, nullptr);
        } else if (probe.stage == 2) {
            Check(Peer::PresentCount(*probe.menu) == probe.settled_presents,
                "stationary popup submits no repeated layered-window presents for 300ms");
            Peer::HoverRow(*probe.menu, 1);
            Peer::MoveToRow(*probe.menu, 0);
            Check(Peer::PresentCount(*probe.menu) > probe.settled_presents,
                "hover still redraws the popup after its animation becomes idle");
            SetTimer(window, kAnimationProbeTimer, 300, nullptr);
        } else if (probe.stage == 3) {
            Check(Peer::SubOpen(*probe.menu), "hover submenu dwell still opens during the idle modal loop");
            probe.settled_presents = Peer::PresentCount(*probe.menu);
            SetTimer(window, kAnimationProbeTimer, 300, nullptr);
        } else {
            Check(Peer::PresentCount(*probe.menu) == probe.settled_presents,
                "stationary popup and open submenu submit no repeated presents for 300ms");
            PostMessageW(Peer::Window(*probe.menu), WM_KEYDOWN, VK_ESCAPE, 0);
            PostMessageW(Peer::Window(*probe.menu), WM_KEYDOWN, VK_ESCAPE, 0);
        }
        ++probe.stage;
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}
LRESULT CALLBACK HistoryOwnerProc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                  UINT_PTR, DWORD_PTR data) {
    auto& probe = *reinterpret_cast<HistoryProbe*>(data);
    if (message == kHistoryInteraction) {
        probe.interact();
        return 0;
    }
    if (message == WM_TIMER && wp == kHistoryInteraction) {
        probe.timed_out = true;
        probe.menu->Dismiss();
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}
LRESULT CALLBACK ToggleOwnerProc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                 UINT_PTR, DWORD_PTR data) {
    auto& probe = *reinterpret_cast<ToggleProbe*>(data);
    if (message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK) {
        ++probe.owner_presses;
        return 0;
    }
    if (message == kObserveToggleSubmenu) {
        probe.saw_submenu = pulse::ui::FluentMenuTestPeer::SubOpen(*probe.menu);
        if (wp) pulse::ui::FluentMenuTestPeer::ChooseSubRow(*probe.menu, 1);
        return 0;
    }
    if (message == WM_TIMER && wp == kToggleTimeout) {
        probe.timed_out = true;
        probe.menu->Dismiss();
        return 0;
    }
    return DefSubclassProc(window, message, wp, lp);
}
pulse::ui::FluentMenuItem Item(int command, const wchar_t* text) {
    pulse::ui::FluentMenuItem item;
    item.command = command;
    item.text = text;
    return item;
}
bool SaveScreen(const std::filesystem::path& path, RECT rect) {
    using namespace pulse::ui;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, rect.right - rect.left, rect.bottom - rect.top);
    HGDIOBJ old = SelectObject(memory, bitmap);
    const bool copied = BitBlt(memory, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
        screen, rect.left, rect.top, SRCCOPY | CAPTUREBLT) != FALSE;
    if (!copied) std::printf("menu screen capture failed: %lu\n", GetLastError());
    SelectObject(memory, old);
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmap> image;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    bool saved = copied && SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
        CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) &&
        SUCCEEDED(factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &image)) &&
        SUCCEEDED(factory->CreateStream(&stream)) &&
        SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) &&
        SUCCEEDED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)) &&
        SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr));
    if (saved) saved = SUCCEEDED(frame->WriteSource(image.get(), nullptr)) &&
        SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit());
    DeleteObject(bitmap); DeleteDC(memory); ReleaseDC(nullptr, screen);
    return saved;
}
}

int wmain(int argc, wchar_t** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    using namespace pulse::ui;
    if (argc == 2 && wcscmp(argv[1], L"--popup-placement") == 0) {
        const RECT work{-1920, -100, 0, 940};
        const auto inside = ConstrainPopupOrigin({-1000, 200}, {300, 600}, work);
        Check(inside.x == -1000 && inside.y == 200, "popup preserves an interior anchor");
        const auto trailing = ConstrainPopupOrigin({-50, 900}, {300, 600}, work);
        Check(trailing.x == -300 && trailing.y == 340, "popup clamps trailing work-area edges");
        const auto oversized = ConstrainPopupOrigin({-50, 900}, {2200, 1250}, work);
        Check(oversized.x == work.left && oversized.y == work.top,
            "oversized popup uses ordered bounds at high DPI on a small work area");
        const auto leading = ConstrainPopupOrigin({-3000, -500}, {300, 600}, work);
        Check(leading.x == work.left && leading.y == work.top, "popup clamps leading edges on a negative monitor");
        for (const RECT area : {RECT{0, 0, 1920, 1040}, RECT{0, 0, 320, 240},
                                RECT{-300, -100, 0, 940}}) {
            const float scale = FitPopupScale(2.0f, 292.0f, 599.0f, 24, area);
            const SIZE size{static_cast<LONG>(std::lround(292.0f * scale)) + 48,
                            static_cast<LONG>(std::lround(599.0f * scale)) + 48};
            const auto origin = ConstrainPopupOrigin({area.right, area.bottom}, size, area);
            Check(scale >= 0.25f && scale <= 2.0f && size.cx <= area.right - area.left &&
                size.cy <= area.bottom - area.top, "fitted popup surface fits the small work area");
            Check(origin.y + 24 + 591.0f * scale <= area.bottom && origin.x >= area.left &&
                origin.x + size.cx <= area.right,
                "fitted popup accept row remains reachable at trailing work-area edge");
        }
        Check(FitPopupScale(1.0f, 292.0f, 599.0f, 24, RECT{0, 0, 1920, 1040}) == 1.0f,
            "fitting popup preserves requested DPI scale");
        return failures ? 1 : 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--command-state") == 0) {
        FluentMenuModel model;
        auto pending = Item(8001, L"Shell action");
        pending.enabled = false;
        auto parent = Item(0, L"Shell submenu");
        parent.enabled = false;
        parent.children.push_back(pending);
        model.SetItems({pending, parent});
        model.Layout(nullptr, 1.0f);
        const auto width = model.WidthPx(), height = model.HeightPx();
        auto live = pending;
        live.command = 8257; live.enabled = true;
        parent.enabled = true; parent.children = {live};
        Check(model.PatchCommands({live, parent}) && model.At(0)->command == live.command &&
            model.At(0)->enabled && model.At(1)->enabled && model.At(1)->children.front().enabled &&
            model.At(1)->children.front().command == live.command,
            "pending Shell rows and submenu commands enable when the current session arrives");
        Check(model.WidthPx() == width && model.HeightPx() == height,
            "enabling current commands preserves popup geometry");
        live.text = L"Different action";
        Check(!model.PatchCommands({live, parent}) && model.At(0)->text == pending.text,
            "command patch still refuses changed captions and preserves the displayed identity");
        return failures ? 1 : 0;
    }
    if (argc == 2 && wcscmp(argv[1], L"--live-refresh") == 0) {
        FluentMenuModel model;
        auto create = Item(186, L"New"); create.live_update = true;
        create.children = {Item(30, L"Folder"), Item(31, L"File")};
        auto stable = Item(1, L"Open");
        auto loading = Item(0, L"Loading"); loading.live_update = true; loading.enabled = false;
        model.SetItems({create, stable, loading}); model.Layout(nullptr, 1);
        const float stable_y = model.RowTopPx(1);
        create.children.push_back(Item(8012, L"Office document"));
        auto shell = Item(8013, L"Shell action"); shell.live_update = true;
        Check(model.ReplaceLiveItems({create, stable, shell}), "async template children and trailing extension section can refresh");
        model.Layout(nullptr, 1);
        Check(model.RowTopPx(1) == stable_y && model.At(0)->children.size() == 3,
            "refresh leaves the existing built-in row at its original position");
        stable.text = L"Changed command";
        Check(!model.ReplaceLiveItems({create, stable, shell}) && model.At(1)->text == L"Open",
            "live refresh still rejects changes to stable command identity");
        return failures ? 1 : 0;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    WNDCLASSW fixture_class{};
    fixture_class.hInstance = GetModuleHandleW(nullptr);
    fixture_class.lpszClassName = L"PulseMenuMaterialFixture";
    fixture_class.lpfnWndProc = [](HWND window, UINT message, WPARAM wp, LPARAM lp) -> LRESULT {
        if (message == WM_ERASEBKGND) return 1;
        if (message == WM_PAINT) {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(window, &paint);
            if (GetWindowLongPtrW(window, GWLP_USERDATA)) {
                for (int x = 0; x < 1000; x += 100) {
                    HBRUSH brush = CreateSolidBrush(x % 200 ? RGB(60, 170, 225) : RGB(220, 90, 160));
                    RECT stripe{x, 0, x + 100, 520};
                    FillRect(dc, &stripe, brush);
                    DeleteObject(brush);
                }
            }
            EndPaint(window, &paint);
            return 0;
        }
        return DefWindowProcW(window, message, wp, lp);
    };
    RegisterClassW(&fixture_class);
    HWND owner = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        fixture_class.lpszClassName, L"", WS_POPUP,
        -30000, -30000, 700, 400, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    {
        Compositor compositor;
        Check(owner && compositor.Init(owner), "create menu rendering host");
        if (argc == 2 && wcscmp(argv[1], L"--bottom-placement") == 0) {
            for (float scale : {1.0f, 1.5f}) {
                for (bool oversized : {false, true}) {
                    FluentMenu menu;
                    std::vector<FluentMenuItem> rows(oversized ? 300 : 8, Item(1, L"Command"));
                    Check(menu.Create(owner, &compositor, scale) &&
                        FluentMenuTestPeer::BottomPlacement(menu, std::move(rows), oversized),
                        oversized ? "oversized menu uses full work height" : "bottom menu shifts up without scrolling");
                }
            }
            DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--pointer") == 0) {
            std::vector<FluentMenuItem> rows;
            for (int i = 0; i < 8; ++i) rows.push_back(Item(100 + i, L"Command"));
            auto child = rows;
            child[1].children = rows;
            child[1].children.insert(child[1].children.end(), rows.begin(), rows.end());
            rows[1].children = child;
            rows.resize(3);
            for (float scale : {1.0f, 1.25f}) {
                for (bool left : {false, true}) {
                    FluentMenu menu;
                    const bool ready = menu.Create(owner, &compositor, scale) && FluentMenuTestPeer::Begin(menu, rows);
                    Check(ready, "create pointer test menu");
                    if (ready) FluentMenuTestPeer::PointerCases(menu, left, Check);
                }
            }
            DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--quick-actions") == 0) {
            using Peer = FluentMenuTestPeer;
            FluentMenuItem strip;
            strip.quick_swatches = {{71, {}, false, false, L"\xE8C6", L"Cut"},
                                    {72, {}, false, false, L"\xE8C8", L"Copy"},
                                    {73, {}, false, false, L"\xE8AC", L"Rename"},
                                    {74, {}, false, false, L"\xE74D", L"Delete"}};
            for (const float scale : {1.0f, 1.5f}) {
                FluentMenu menu;
                Check(menu.Create(owner, &compositor, scale) &&
                    Peer::Begin(menu, {strip, Item(80, L"Open")}), "create keyboard action strip");
                for (const auto key : {VK_DOWN, VK_LEFT, VK_RIGHT, VK_RIGHT, VK_RIGHT, VK_RIGHT, VK_LEFT, VK_RETURN})
                    Peer::Key(menu, key);
                Check(Peer::Result(menu) == 73, "keyboard selection clamps at both ends and invokes Rename after reversal");
            }
            DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--filter-edit-animation") == 0) {
            using Peer = FluentMenuTestPeer;
            const auto previous_mode = typography::CurrentTextRenderMode();
            for (const auto mode : {typography::TextRenderMode::Auto, typography::TextRenderMode::Sharp}) {
                typography::SetTextRenderMode(mode);
                for (const bool dark : {false, true}) {
                    FluentMenu menu;
                    Check(menu.Create(owner, &compositor, 1), "create filter animation fixture");
                    menu.SetTheme(dark, HexColor(0xD83B01));
                    Check(Peer::BeginFilter(menu, {Item(1, L"Filtered command")}), "begin filter editor entry animation");
                    const HWND edit = Peer::FilterEdit(menu);
                    const auto same_opacity = [&] {
                        BYTE alpha = 0; DWORD flags = 0;
                        return GetLayeredWindowAttributes(edit, nullptr, &alpha, &flags) &&
                            (flags & LWA_ALPHA) && alpha == Peer::Alpha(menu);
                    };
                    Check(IsWindowVisible(edit) && same_opacity(), "filter editor shares the first partial-opacity entry frame");
                    SynchronizeChildEditBackend(compositor, edit);
                    InvalidateRect(edit, nullptr, TRUE);
                    UpdateWindow(edit);
                    Check(same_opacity(), "editor backend synchronization and repaint retain the entry opacity");
                    Peer::Progress(menu);
                    Check(same_opacity(), "filter editor follows subsequent entry frames");
                    Peer::FullyVisible(menu);
                    Check(IsWindowVisible(edit) && same_opacity(), "filter editor reaches full opacity with the menu");
                    Peer::Close(menu);
                    Check(Peer::Closing(menu) && IsWindowVisible(edit), "filter editor remains visible when menu exit begins");
                    const auto closing_query = Peer::FilterQuery(menu);
                    const auto closing_animation = Peer::AnimationStart(menu);
                    const auto closing_presents = Peer::PresentCount(menu);
                    const auto closing_alpha = Peer::Alpha(menu);
                    const auto closing_bounds = Peer::Bounds(menu);
                    const int closing_command = Peer::CommandAt(menu, 0);
                    SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Late synchronized text"));
                    SendMessageW(edit, WM_IME_STARTCOMPOSITION, 0, 0);
                    SendMessageW(edit, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"Late IME commit"));
                    SendMessageW(edit, WM_IME_ENDCOMPOSITION, 0, 0);
                    const auto after_commit_bounds = Peer::Bounds(menu);
                    Check(Peer::FilterQuery(menu) == closing_query && Peer::Count(menu) == 1 &&
                        Peer::CommandAt(menu, 0) == closing_command && EqualRect(&closing_bounds, &after_commit_bounds),
                        "late text synchronization and IME commit leave the closing menu model and bounds unchanged");
                    Check(Peer::Closing(menu) && Peer::AnimationStart(menu) == closing_animation &&
                        Peer::PresentCount(menu) == closing_presents && Peer::Alpha(menu) == closing_alpha && same_opacity(),
                        "late edit notifications preserve the active exit animation without another menu present");
                    Peer::Step(menu, 70);
                    Check(IsWindowVisible(edit) && Peer::Alpha(menu) > 0 && Peer::Alpha(menu) < 255 && same_opacity(),
                        "filter editor fades with the menu throughout the exit");
                    Peer::Step(menu, 150);
                    Check(Peer::Hidden(menu) && !IsWindowVisible(edit), "filter editor hides only after the menu exit completes");
                }
            }
            typography::SetTextRenderMode(previous_mode);
            DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--filter-edit-colors") == 0) {
            using Peer = FluentMenuTestPeer;
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create filter edit color fixture");
            HDC dc = CreateCompatibleDC(nullptr);
            Check(dc != nullptr, "create edit color inspection DC");
            for (const bool dark : {false, true}) {
                menu.SetTheme(dark, HexColor(0xD83B01));
                for (const bool contrast : {false, true, false}) {
                    HighContrastFrameScope scope(contrast);
                    const HBRUSH brush = reinterpret_cast<HBRUSH>(SendMessageW(
                        Peer::Window(menu), WM_CTLCOLOREDIT, reinterpret_cast<WPARAM>(dc), 0));
                    LOGBRUSH fill{};
                    Check(GetObjectW(brush, sizeof(fill), &fill) == sizeof(fill), "native edit returns a valid brush");
                    Check(GetTextColor(dc) == ChildEditTextColor(dark), "native edit uses the matching theme foreground");
                    Check(GetBkColor(dc) == ChildEditBackColor(dark) && fill.lbColor == ChildEditBackColor(dark),
                        "native edit text background and returned brush agree after contrast changes");
                }
            }
            DeleteDC(dc);
            DestroyWindow(owner);
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--animation-burst") == 0) {
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create New dropdown under async message load");
            AnimationBurstProbe probe{&menu};
            Check(SetWindowSubclass(owner, AnimationBurstOwnerProc, kAnimationBurstMessage,
                reinterpret_cast<DWORD_PTR>(&probe)) != FALSE, "observe the real modal message loop");
            for (int i = 0; i < 32; ++i) PostMessageW(owner, kAnimationBurstMessage, 0, 0);
            const int result = menu.TrackToolbarPopup({300, 200}, {Item(1, L"Folder"), Item(2, L"Text document")});
            Check(probe.handled == 32 && result == 0 && !menu.IsOpen(),
                "all owner messages complete and the dropdown exits normally");
            RemoveWindowSubclass(owner, AnimationBurstOwnerProc, kAnimationBurstMessage);
            DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--command-refresh-animation") == 0) {
            using Peer = FluentMenuTestPeer;
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create New menu command refresh fixture");
            auto folder = Item(1, L"\u65b0\u5efa\u6587\u4ef6\u5939");
            auto text = Item(2, L"\u6587\u672c\u6587\u6863");
            folder.live_update = text.live_update = true;
            std::vector<FluentMenuItem> items{folder, text};
            Check(Peer::Begin(menu, items), "begin New menu entry animation");
            Peer::Step(menu, 60);
            const auto presents = Peer::PresentCount(menu), animation = Peer::AnimationStart(menu);
            const auto alpha = Peer::Alpha(menu);
            const int offset = Peer::Offset(menu);
            double maximum_ms = 0;
            for (int i = 0; i < 16; ++i) {
                items[1].command = 8000 + i;
                const auto started = std::chrono::steady_clock::now();
                Check(menu.ReplaceItems(items), "accept late native command bindings during entry");
                maximum_ms = std::max(maximum_ms, std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - started).count());
            }
            Check(Peer::PresentCount(menu) == presents,
                "command-only refresh reuses the painted menu without GPU readback or presentation");
            Check(Peer::AnimationStart(menu) == animation && Peer::Alpha(menu) == alpha && Peer::Offset(menu) == offset,
                "command refresh preserves the entry animation progress");
            Check(Peer::CommandAt(menu, 1) == items[1].command, "latest native command binding is installed immediately");
            items[1].enabled = false;
            Check(menu.ReplaceItems(items) && Peer::PresentCount(menu) > presents,
                "changed enabled state still repaints the visible row");
            Peer::ChooseRow(menu, 1);
            Check(menu.IsOpen() && Peer::Result(menu) == 0, "disabled refreshed template cannot execute");
            items.push_back(Item(9000, L"Office document")); items.back().live_update = true;
            Check(menu.ReplaceItems(items) && Peer::Count(menu) == 3,
                "new native templates remain visible during the same popup invocation");
            items[1].enabled = true;
            Check(menu.ReplaceItems(items), "enable the current native template");
            Peer::ChooseRow(menu, 1);
            Check(Peer::Result(menu) == items[1].command, "selection invokes the latest native command");
            std::printf("[COMMAND_REFRESH] updates=16 maximum_ms=%.3f\n", maximum_ms);
            menu.Dismiss(); DestroyWindow(owner); CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && (wcscmp(argv[1], L"--scroll-rendering") == 0 ||
                         wcscmp(argv[1], L"--scroll-cadence") == 0)) {
            const int result = wcscmp(argv[1], L"--scroll-cadence") == 0
                ? FluentMenuTestPeer::RunScrollCadence(owner, compositor)
                : FluentMenuTestPeer::RunScrollRendering(owner, compositor);
            DestroyWindow(owner); CoUninitialize();
            return result;
        }
        if (argc == 2 && wcscmp(argv[1], L"--smooth-scroll") == 0) {
            using Peer = FluentMenuTestPeer;
            std::vector<FluentMenuItem> rows;
            for (int i = 0; i < 100; ++i) rows.push_back(Item(9000 + i, L"Scrollable command"));
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1.0f), "create smooth menu fixture");
            menu.SetMaxVisibleRows(4);
            Check(Peer::Begin(menu, rows), "render constrained menu body");
            Peer::FinishAnimation(menu);
            const float target = Peer::RowHeight(menu) * 3.0f / 8.0f;
            SendMessageW(Peer::Window(menu), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-15)), 0);
            Check(Peer::ScrollPending(menu), "high resolution wheel starts main-menu animation");
            Peer::ScrollFrame(menu, AnimationTimeMs() + 40);
            Check(Peer::ScrollOffset(menu) > 0 && Peer::ScrollOffset(menu) < target && Peer::ScrollPending(menu),
                "main menu renders a fractional intermediate offset");
            const int clicked = Peer::ChooseTopVisible(menu);
            Check(Peer::Result(menu) == clicked && clicked != 0 && !Peer::ScrollPending(menu),
                "click targets the displayed offset and cancels pending scrolling");
            menu.Dismiss();

            Check(Peer::Begin(menu, rows), "reopen main menu for reduced motion");
            Peer::Motion(menu, false);
            const float before = Peer::ScrollOffset(menu);
            SendMessageW(Peer::Window(menu), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-15)), 0);
            Check(!Peer::ScrollPending(menu) && std::abs(Peer::ScrollOffset(menu) - before - target) < 0.1f,
                "disabled motion applies the complete high resolution wheel delta");
            menu.Dismiss();

            auto parent = Item(9200, L"Scrollable flyout");
            parent.children = rows;
            FluentMenu nested;
            Check(nested.Create(owner, &compositor, 1.0f) && Peer::Begin(nested, {parent}),
                "create tall flyout fixture");
            Peer::Open(nested);
            SendMessageW(Peer::SubWindow(nested), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
            Check(Peer::ScrollPending(nested, 0), "flyout wheel starts its own animation");
            Peer::ScrollFrame(nested, AnimationTimeMs() + 40);
            Check(Peer::FlyoutScroll(nested, 0) > 0 && Peer::ScrollPending(nested, 0),
                "flyout advances before reaching its target");
            Peer::Key(nested, VK_DOWN);
            Check(!Peer::ScrollPending(nested, 0), "keyboard reveal cancels flyout momentum");
            SendMessageW(Peer::SubWindow(nested), WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
            nested.Dismiss();
            Check(!Peer::ScrollPending(nested, 0), "hidden flyout stops scrolling");
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--separator-centering") == 0) {
            const auto output = std::filesystem::current_path() /
                L"docs/validation/context-menu-folders-20261029";
            if (!pulse::bench::StreamSnapshots()) std::filesystem::create_directories(output);
            auto first = Item(1, L"打开");
            first.glyph = L"\xE8E5";
            first.separator_after = true;
            auto middle = Item(2, L"查看文件夹最近变化");
            middle.glyph = L"\xE81C";
            middle.separator_after = true;
            auto last = Item(3, L"属性");
            last.glyph = L"\xE946";
            last.shortcut = L"Alt+Enter";
            const std::vector<FluentMenuItem> items{first, middle, last};
            for (const float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
                FluentMenuModel model;
                model.SetItems(items);
                model.Layout(compositor.DwriteFactory(), scale);
                const float row_top = model.RowTopPx(1);
                const float center = row_top + model.RowHeightPx() * 0.5f;
                const float above = fluent::MenuSeparatorCenter(
                    model.RowTopPx(0) + model.RowHeightPx(), scale);
                const float below = fluent::MenuSeparatorCenter(row_top + model.RowHeightPx(), scale);
                Check(std::abs(center - (above + below) * 0.5f) < 0.01f,
                    "single row is centered between its two separator slots at each DPI");
                Check(model.HitTestRow(above) == -1 && model.HitTestRow(below) == -1 &&
                    model.HitTestRow(center) == 1,
                    "separator slots stay inactive and the centered row remains clickable");
                compositor.RecreateTextFormats(scale);
                for (const bool dark : {false, true}) {
                    FluentMenu menu;
                    Check(menu.Create(owner, &compositor, scale), "create separator rendering fixture");
                    menu.SetTheme(dark, HexColor(0x0078D4));
                    menu.SetFilterMinWidth(320);
                    const auto filename = std::wstring(dark ? L"separator-dark-" : L"separator-light-") +
                        std::to_wstring(static_cast<int>(scale * 100)) + L".png";
                    Check(FluentMenuTestPeer::Snapshot(menu, output / filename, items),
                        "capture production separator and text rendering");
                }
            }
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--sidebar-pins") == 0) {
            wchar_t fixture_root[32768]{};
            GetEnvironmentVariableW(L"PULSE_TEST_FIXTURE_ROOT", fixture_root, ARRAYSIZE(fixture_root));
            const auto output = fixture_root[0] ? std::filesystem::path(fixture_root)
                : std::filesystem::current_path() / L"bench_data/sidebar-pin-menus";
            std::filesystem::create_directories(output);
            for (const auto* language : {L"zh-CN", L"en-US"}) {
                pulse::l10n::SetLanguage(language);
                for (const float scale : {1.0f, 1.5f}) for (const bool dark : {false, true}) {
                    compositor.RecreateTextFormats(scale);
                    FluentMenu menu;
                    Check(menu.Create(owner, &compositor, scale), "create shared sidebar pin menu renderer");
                    menu.SetTheme(dark, HexColor(0x0078D4));
                    for (const auto kind : {pulse::app::SidebarPinnedKind::QuickAccess,
                                            pulse::app::SidebarPinnedKind::Workspace}) {
                        const auto items = pulse::app::BuildSidebarPinMenu(kind);
                        FluentMenuModel model;
                        model.SetItems(items);
                        model.Layout(compositor.DwriteFactory(), scale, 0, &compositor);
                        bool labels_fit = true;
                        for (int row = 0; row < model.Count(); ++row) labels_fit &= !model.LabelTruncated(row);
                        Check(labels_fit,
                            "Open, workspace Rename and section-specific Unpin labels fit at each language and DPI");
                        const auto filename = std::wstring(language) +
                            (kind == pulse::app::SidebarPinnedKind::QuickAccess ? L"-quick" : L"-workspace") +
                            (dark ? L"-dark-" : L"-light-") +
                            std::to_wstring(static_cast<int>(scale * 100)) + L".png";
                        Check(menu.SaveDebugSnapshot((output / filename).c_str(), items, 1),
                            "capture the shared pin menu with the production popup renderer");
                    }
                }
            }
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--dropdown-animation") == 0) {
            using Peer = FluentMenuTestPeer;
            wchar_t fixture_root[32768]{};
            GetEnvironmentVariableW(L"PULSE_TEST_FIXTURE_ROOT", fixture_root, ARRAYSIZE(fixture_root));
            auto evidence = fixture_root[0] ? std::filesystem::path(fixture_root)
                : std::filesystem::current_path() / L"docs/validation/font-popup-20261024";
            evidence.make_preferred();
            if (!pulse::bench::StreamSnapshots()) std::filesystem::create_directories(evidence);
            for (const float scale : {1.0f, 1.5f}) for (const bool dark : {false, true}) {
                compositor.RecreateTextFormats(scale);
                for (const auto* label : {L"新建", L"排序", L"分组", L"搜索历史"}) {
                    FluentMenu menu;
                    Check(menu.Create(owner, &compositor, scale), "create dropdown animation fixture");
                    menu.SetTheme(dark, HexColor(0x0078D4));
                    Peer::Retract(menu, true);
                    const std::vector<FluentMenuItem> items{Item(1, label), Item(2, L"中文文件名称 example.txt")};
                    Check(Peer::Begin(menu, items), "render real dropdown surface");
                    Peer::Step(menu, 60);
                    const auto opening_alpha = Peer::Alpha(menu);
                    const auto opening_offset = Peer::Offset(menu);
                    Check(opening_alpha > 0 && opening_alpha < 255 && opening_offset < 0,
                        "dropdown entry has intermediate opacity and position");
                    Peer::ChooseRow(menu, 1);
                    Check(Peer::Closing(menu) && Peer::Result(menu) == 2 &&
                        Peer::Alpha(menu) == opening_alpha && Peer::Offset(menu) == opening_offset,
                        "selection starts exit at the current opacity and pose without flashing");
                    Peer::ChooseRow(menu, 0);
                    Check(Peer::Result(menu) == 2, "exit ignores repeated clicks and preserves the selected command");
                    Peer::Step(menu, 70);
                    Check(menu.IsOpen() && Peer::Alpha(menu) > 0 && Peer::Alpha(menu) < opening_alpha &&
                        Peer::Offset(menu) < opening_offset, "exit retracts from partial entry while fading without a position jump");
                    Peer::Step(menu, 150);
                    Check(Peer::Hidden(menu) && Peer::Result(menu) == 2, "exit completes and returns the selected command");
                    Check(Peer::Begin(menu, items), "reopen dropdown after exit");
                    Peer::Step(menu, 210);
                    Check(Peer::Alpha(menu) == 255 && Peer::Offset(menu) == 0, "entry settles after 200ms");
                    const auto name = std::wstring(label) + (dark ? L"-dark-" : L"-light-") +
                        std::to_wstring(static_cast<int>(scale * 100)) + L".png";
                    Check(Peer::Snapshot(menu, evidence / name, items), "encode production dropdown visual evidence");
                    Peer::Close(menu);
                    Peer::Step(menu, 70);
                    Check(Peer::Alpha(menu) > 0 && Peer::Alpha(menu) < 255 && Peer::Offset(menu) < 0,
                        "full-opacity dropdown retracts toward its opening origin while fading out");
                    Peer::Motion(menu, false);
                    Peer::Step(menu, 80);
                    Check(Peer::Hidden(menu), "disabling system motion during exit hides immediately");
                    Check(Peer::Begin(menu, items), "reopen reduced-motion fixture");
                    Peer::Motion(menu, false);
                    Peer::Step(menu, 0);
                    Check(Peer::Alpha(menu) == 255 && Peer::Offset(menu) == 0, "reduced-motion entry is immediately visible");
                    Peer::Close(menu);
                    Check(Peer::Hidden(menu), "reduced-motion close is immediate");
                    Peer::Retract(menu, false);
                    Check(Peer::Begin(menu, items), "reuse the menu for a right-click context popup");
                    Peer::Step(menu, 210);
                    Peer::Close(menu);
                    Peer::Step(menu, 70);
                    Check(Peer::Alpha(menu) > 0 && Peer::Alpha(menu) < 255 && Peer::Offset(menu) == 0,
                        "right-click popup retains its existing fade-only dismissal");
                    Peer::Step(menu, 150);
                    Check(Peer::Hidden(menu), "right-click popup still completes dismissal");
                }
            }
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--nested") == 0) {
            using Peer = FluentMenuTestPeer;
            auto vendor = Item(900, L"7-Zip");
            vendor.children = {Item(8101, L"Open archive"), Item(8102, L"Extract here")};
            auto more = Item(901, L"More options"); more.live_update = true;
            const auto stable = Item(1, L"Open");
            auto loading = Item(0, L"Loading"); loading.enabled = false;
            auto pending = more; pending.children = {loading};
            more.children = {vendor, Item(8103, L"Other extension")};
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create nested menu popup");
            Check(Peer::Begin(menu, {stable, pending}), "begin pending nested extension menu");
            Peer::ChooseRow(menu, 1);
            Peer::ChooseSubRow(menu, 0);
            Check(menu.IsOpen() && Peer::Depth(menu) == 1 && Peer::Result(menu) == 0,
                "disabled pending placeholder cannot execute or close its parent");
            Check(menu.ReplaceItems({stable, more}) && Peer::Depth(menu) == 1,
                "async placeholder becomes vendor groups while More options stays open");
            Peer::ChooseSubRow(menu, 0);
            Check(Peer::Depth(menu) == 2 && Peer::Result(menu) == 0,
                "clicking nested vendor header opens a third menu without executing header ID");
            Peer::ChooseSubRow(menu, 1, 1);
            Check(Peer::Closing(menu), "third-level command starts menu dismissal");
            Peer::Step(menu, 1000);
            Check(Peer::Hidden(menu) && Peer::Result(menu) == 8102,
                "third-level window mouse selection returns its leaf command");

            Check(Peer::Begin(menu, {stable, more}), "begin nested async command refresh");
            Peer::ChooseRow(menu, 1); Peer::ChooseSubRow(menu, 0);
            vendor.children[0].command = 8201; vendor.children[1].command = 8202;
            more.children[0] = vendor;
            Check(menu.ReplaceItems({stable, more}) && Peer::Depth(menu) == 2,
                "command ID refresh preserves both open flyouts");
            Peer::ChooseSubRow(menu, 0, 1);
            Check(Peer::Result(menu) == 8201, "third-level selection uses refreshed IDs instead of stale session IDs");

            Check(Peer::Begin(menu, {stable, more}), "begin nested live enabled-state refresh");
            Peer::ChooseRow(menu, 1); Peer::ChooseSubRow(menu, 0);
            Check(menu.UpdateCommandState(8201, L"Preparing archive", false) && Peer::Depth(menu) == 2,
                "live command state propagates through every open flyout copy");
            Peer::ChooseSubRow(menu, 0, 1);
            Check(menu.IsOpen() && Peer::Result(menu) == 0, "disabled refreshed nested command cannot execute its prior ID");
            Check(menu.UpdateCommandState(900, L"7-Zip", false) && Peer::Depth(menu) == 1,
                "disabling an open vendor closes its descendant while preserving More options");
            Check(menu.UpdateCommandState(901, L"More options", false) && Peer::Depth(menu) == 0,
                "disabling the extension header closes its complete descendant chain");
            menu.Dismiss();

            Check(Peer::Begin(menu, {stable, more}), "begin moved nested parent refresh");
            Peer::ChooseRow(menu, 1); Peer::ChooseSubRow(menu, 0);
            more.children.insert(more.children.begin(), Item(8300, L"Earlier extension"));
            more.children[1].children[1].command = 8302;
            Check(menu.ReplaceItems({stable, more}) && Peer::Depth(menu) == 2,
                "async sibling insertion reanchors the open vendor by its identity");
            Peer::ChooseSubRow(menu, 1, 1);
            Check(Peer::Result(menu) == 8302, "reanchored third menu executes its current subtree");

            Check(Peer::Begin(menu, {stable, more}), "begin nested hover and stepwise keyboard close");
            Peer::ChooseRow(menu, 1);
            Peer::MoveSubRow(menu, 1, 0); Peer::ExpireDwell(menu);
            Check(Peer::Depth(menu) == 2, "nested header hover schedules and opens its own descendant");
            Peer::Key(menu, VK_ESCAPE);
            Check(menu.IsOpen() && Peer::Depth(menu) == 1, "Escape closes only the deepest flyout");
            Peer::Key(menu, VK_RIGHT);
            Check(Peer::Depth(menu) == 2, "Right reopens the selected nested header");
            const HWND stale_child = Peer::FlyoutWindow(menu, 1);
            Peer::MoveSubRow(menu, 2, 0);
            Check(Peer::Depth(menu) == 1, "hovering a parent sibling closes its descendants");
            SendMessageW(stale_child, WM_LBUTTONUP, 0, MAKELPARAM(60, 42));
            Check(menu.IsOpen() && Peer::Result(menu) == 0, "queued input to a hidden descendant cannot invoke a root row");
            Peer::Key(menu, VK_LEFT);
            Check(menu.IsOpen() && Peer::Depth(menu) == 0, "Left returns from the remaining flyout to the root");
            menu.Dismiss();

            Check(Peer::Begin(menu, {stable, more}), "begin nested removal refresh");
            Peer::ChooseRow(menu, 1); Peer::ChooseSubRow(menu, 1);
            auto removed = more; removed.children = {Item(8401, L"Replacement extension")};
            Check(menu.ReplaceItems({stable, removed}) && Peer::Depth(menu) == 1,
                "removing an open vendor closes only its stale descendant");
            Check(menu.ReplaceItems({stable}) && Peer::Depth(menu) == 0,
                "removing the async extension section closes its complete flyout chain");
            menu.Dismiss();

            auto tall_vendor = vendor;
            tall_vendor.children.clear();
            for (int row = 0; row < 100; ++row)
                tall_vendor.children.push_back(Item(8500 + row, (L"Command " + std::to_wstring(row)).c_str()));
            auto tall_more = more; tall_more.children = {tall_vendor};
            for (const float scale : {1.0f, 1.5f}) {
                FluentMenu sized;
                Check(sized.Create(owner, &compositor, scale) && Peer::Begin(sized, {stable, tall_more}),
                    "create edge-positioned nested menu at requested scale");
                Peer::PlaceNearBottomRight(sized);
                Peer::ChooseRow(sized, 1); Peer::ChooseSubRow(sized, 0);
                Check(Peer::Depth(sized) == 2 && Peer::CardsInWorkArea(sized),
                    "nested cards flip and clamp inside monitor work area including tall child menus");
                SendMessageW(Peer::FlyoutWindow(sized, 1), WM_MOUSEWHEEL,
                    MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
                Check(Peer::ScrollPending(sized, 1), "third-level wheel starts smooth scrolling");
                Peer::ScrollFrame(sized, AnimationTimeMs() + 40);
                Check(Peer::FlyoutScroll(sized, 1) > 0.0f,
                    "mouse wheel scrolls the targeted third-level popup");
                Peer::Key(sized, VK_UP);
                Check(Peer::FlyoutHover(sized, 1) == 0, "keyboard enters the first enabled tall-menu command");
                Peer::Key(sized, VK_UP);
                Check(Peer::FlyoutHover(sized, 1) == 99, "keyboard wraps to the last tall-menu row");
                Peer::ChooseSubRow(sized, 99, 1);
                Check(Peer::Result(sized) == 8599, "keyboard scrolling keeps the final tall-menu command mouse reachable");
            }

            more.children = {vendor, Item(8103, L"Other extension")};
            const auto evidence = std::filesystem::path(L"bench_data/fluent_nested_20261022");
            std::filesystem::create_directories(evidence);
            for (const bool dark : {false, true}) {
                FluentMenu visual;
                Check(visual.Create(owner, &compositor, 1.5f), "create 150 percent nested visual fixture");
                visual.SetTheme(dark, D2D1::ColorF(0.0f, 0.47f, 0.83f));
                Check(Peer::Begin(visual, {stable, more}), "render nested visual fixture");
                Peer::FullyVisible(visual);
                Peer::ChooseRow(visual, 1); Peer::ChooseSubRow(visual, 0);
                Peer::Key(visual, VK_DOWN);
                DwmFlush();
                Check(SaveScreen(evidence / (dark ? L"nested_150_dark.png" : L"nested_150_light.png"), Peer::Bounds(visual)),
                    "capture three actual popup windows at 150 percent scale");
                visual.Dismiss();
                Check(Peer::Begin(visual, {stable, tall_more}), "render nested scroll visual fixture");
                Peer::PlaceNearBottomRight(visual);
                Peer::ChooseRow(visual, 1); Peer::ChooseSubRow(visual, 0);
                Peer::Key(visual, VK_UP); Peer::Key(visual, VK_UP);
                DwmFlush();
                Check(SaveScreen(evidence / (dark ? L"nested_edge_scroll_150_dark.png" : L"nested_edge_scroll_150_light.png"), Peer::Bounds(visual)),
                    "capture screen-edge cascade and keyboard-scrolled child popup");
                visual.Dismiss();
            }

            HistoryProbe probe{&menu};
            SetWindowSubclass(owner, HistoryOwnerProc, kHistoryInteraction, reinterpret_cast<DWORD_PTR>(&probe));
            probe.interact = [&] {
                for (WPARAM key : {VK_DOWN, VK_RIGHT, VK_RIGHT, VK_DOWN, VK_RETURN})
                    PostMessageW(Peer::Window(menu), WM_KEYDOWN, key, 0);
            };
            SetTimer(owner, kHistoryInteraction, 3000, nullptr);
            PostMessageW(owner, kHistoryInteraction, 0, 0);
            const int key_result = menu.TrackPopup({300, 200}, {stable, more});
            KillTimer(owner, kHistoryInteraction);
            Check(!probe.timed_out && key_result == 8202,
                "real modal loop routes Down Right Right Down Enter to the nested leaf");
            probe.interact = [&] {
                Peer::ChooseRow(menu, 1); Peer::ChooseSubRow(menu, 0);
                PostMessageW(owner, WM_LBUTTONDOWN, 0, 0);
            };
            SetTimer(owner, kHistoryInteraction, 3000, nullptr);
            PostMessageW(owner, kHistoryInteraction, 0, 0);
            const int outside_result = menu.TrackPopup({300, 200}, {stable, more});
            KillTimer(owner, kHistoryInteraction);
            Check(!probe.timed_out && outside_result == 0 && Peer::Hidden(menu),
                "outside click in real modal loop dismisses every nested window");
            RemoveWindowSubclass(owner, HistoryOwnerProc, kHistoryInteraction);
            DestroyWindow(owner);
            Check(ForegroundBelongsToAnotherProcess(), "nested menu tests preserve foreground activation");
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--animation-idle") == 0) {
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create idle animation popup");
            FluentMenuTestPeer::Motion(menu, true);
            auto create = Item(186, L"New");
            create.children = {Item(30, L"Folder"), Item(31, L"File")};
            AnimationProbe probe{&menu};
            Check(SetWindowSubclass(owner, AnimationOwnerProc, kAnimationProbeTimer,
                reinterpret_cast<DWORD_PTR>(&probe)) != FALSE, "observe timed real modal loop animation");
            SetTimer(owner, kAnimationProbeTimer, 40, nullptr);
            const int result = menu.TrackPopup({300, 200}, {create, Item(1, L"Open")});
            KillTimer(owner, kAnimationProbeTimer);
            Check(probe.stage == 5 && result == 0 && !menu.IsOpen() &&
                !IsWindowVisible(FluentMenuTestPeer::Window(menu)) && !FluentMenuTestPeer::SubOpen(menu),
                "Escape closes the submenu and completes the popup exit animation");
            Check(FluentMenuTestPeer::PresentCount(menu) > probe.settled_presents + 1,
                "exit animation resumes presentation after the stationary interval");
            RemoveWindowSubclass(owner, AnimationOwnerProc, kAnimationProbeTimer);
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--history-refresh") == 0) {
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create search history popup");
            HWND edit = CreateWindowExW(0, L"EDIT", L"saved draft", WS_CHILD | WS_VISIBLE,
                20, 20, 400, 32, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
            Check(edit != nullptr, "create borrowed search editor");
            HistoryProbe probe{&menu};
            Check(SetWindowSubclass(owner, HistoryOwnerProc, 94, reinterpret_cast<DWORD_PTR>(&probe)) != FALSE,
                "observe real popup interactions");
            for (const int initial_count : {16, 1, 6, 3}) {
                std::vector<std::wstring> entries;
                for (int i = 0; i < initial_count; ++i) entries.push_back(L"Entry " + std::to_wstring(i));
                std::wstring visible_filter;
                const auto items_for = [&](const std::wstring& query = L"") {
                    std::vector<FluentMenuItem> items{Item(0, L"Search history")};
                    items.front().enabled = false;
                    for (size_t i = 0; i < entries.size(); ++i) {
                        if (!query.empty() && entries[i].find(query) == std::wstring::npos) continue;
                        auto item = Item(100 + static_cast<int>(i), entries[i].c_str());
                        item.trailing_command = 1000 + static_cast<int>(i);
                        items.push_back(std::move(item));
                    }
                    if (items.size() == 1) {
                        auto empty = Item(0, L"History empty");
                        empty.enabled = false;
                        items.push_back(std::move(empty));
                    } else if (query.empty()) {
                        items.push_back(Item(2, L"Clear history"));
                    }
                    return items;
                };
                int handled = 0;
                bool refresh_succeeded = true;
                const auto action = [&](int command) {
                    if (command == 2) entries.clear();
                    else if (command >= 1000 && command < 1000 + static_cast<int>(entries.size()))
                        entries.erase(entries.begin() + command - 1000);
                    else return false;
                    ++handled;
                    refresh_succeeded = menu.ReplaceFilterItems(items_for(visible_filter)) && refresh_succeeded;
                    return true;
                };
                probe.interact = [&] {
                    FluentMenuTestPeer::FinishAnimation(menu);
                    if (initial_count == 6) SetWindowTextW(edit, L"Entry 1");
                    const auto* expected_query = initial_count == 6 ? L"Entry 1" : L"saved draft";
                    const int row = initial_count == 16 ? 5 : 1;
                    FluentMenuTestPeer::HoverRow(menu, row);
                    if (initial_count == 16) FluentMenuTestPeer::Scroll(menu, 96.0f);
                    const auto scroll = FluentMenuTestPeer::ScrollOffset(menu);
                    const auto animation = FluentMenuTestPeer::AnimationStart(menu);
                    const HWND popup = FluentMenuTestPeer::Window(menu);
                    const HWND focus = GetFocus();
                    RECT before{}; GetWindowRect(popup, &before);
                    SendMessageW(edit, EM_SETSEL, 1, 4);
                    FluentMenuTestPeer::ChooseTrailing(menu, row);
                    RECT after{}; GetWindowRect(popup, &after);
                    DWORD first = 0, last = 0;
                    SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&first), reinterpret_cast<LPARAM>(&last));
                    wchar_t text[64]{}; GetWindowTextW(edit, text, ARRAYSIZE(text));
                    Check(handled == 1 && entries.size() == static_cast<size_t>(initial_count - 1) && refresh_succeeded,
                        "trailing delete refreshes results inside the active modal invocation");
                    Check(menu.IsOpen() && popup == FluentMenuTestPeer::Window(menu) && IsWindowVisible(popup) &&
                        before.left == after.left && before.top == after.top && before.right == after.right,
                        "deletion keeps the same visible popup at its original position and width");
                    Check(FluentMenuTestPeer::Alpha(menu) == 255 && FluentMenuTestPeer::Offset(menu) == 0 &&
                        FluentMenuTestPeer::AnimationStart(menu) == animation,
                        "deletion does not replay the fade or slide animation");
                    Check(menu.LastFilterQuery() == expected_query && wcscmp(text, expected_query) == 0 &&
                        first == 1 && last == 4 && GetFocus() == focus,
                        "deletion preserves the borrowed editor text selection and focus");
                    if (initial_count == 16) {
                        Check(FluentMenuTestPeer::ScrollOffset(menu) == scroll,
                            "deletion preserves an existing results scroll offset");
                        FluentMenuTestPeer::HoverRow(menu, FluentMenuTestPeer::Count(menu) - 1);
                        FluentMenuTestPeer::Enter(menu);
                        Check(handled == 2 && entries.empty() && menu.IsOpen() && IsWindowVisible(popup) &&
                            FluentMenuTestPeer::Count(menu) == 2 && FluentMenuTestPeer::HoverRow(menu) == -1 &&
                            FluentMenuTestPeer::ScrollOffset(menu) == 0,
                            "keyboard clear retains the popup and clamps the empty-state scroll and hover");
                    } else if (initial_count == 1 || initial_count == 6) {
                        Check(FluentMenuTestPeer::Count(menu) == 2 && FluentMenuTestPeer::HoverRow(menu) == -1 &&
                            FluentMenuTestPeer::ScrollOffset(menu) == 0,
                            "deleting the last entry keeps the existing empty state visible");
                        if (initial_count == 6) {
                            Check(entries[1] == L"Entry 2" && visible_filter == L"Entry 1",
                                "filtered deletion removes the original entry and retains the active filter");
                        }
                    } else {
                        FluentMenuTestPeer::HoverRow(menu, 1);
                        FluentMenuTestPeer::Enter(menu);
                        return;
                    }
                    menu.Dismiss();
                };
                menu.SetExternalFilterEdit(edit);
                SetWindowTextW(edit, L"saved draft");
                menu.SetAnchorRect({320, 170, 720, 202});
                menu.SetInitialFilterText(L"saved draft");
                menu.SetMaxVisibleRows(9);
                menu.SetFilterMinWidth(400);
                menu.SetHoverFirstOnOpen(false);
                SetTimer(owner, kHistoryInteraction, 1500, nullptr);
                PostMessageW(owner, kHistoryInteraction, 0, 0);
                const int result = menu.TrackPopup({320, 170}, items_for(),
                    [&](const std::wstring& query) { visible_filter = query; return items_for(query); }, false, action);
                KillTimer(owner, kHistoryInteraction);
                Check(!probe.timed_out && result == (initial_count == 3 ? 100 : 0),
                    "ordinary history selection still returns the updated command and closes the popup");
            }
            RemoveWindowSubclass(owner, HistoryOwnerProc, 94);
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 2 && wcscmp(argv[1], L"--toggle") == 0) {
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create toggle popup");
            ToggleProbe probe{&menu};
            Check(SetWindowSubclass(owner, ToggleOwnerProc, 93, reinterpret_cast<DWORD_PTR>(&probe)) != FALSE,
                "observe owner presses delivered by the real modal loop");
            RECT anchor{10, 10, 60, 40};
            MapWindowPoints(owner, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
            auto create = Item(186, L"New");
            create.children = {Item(30, L"Folder"), Item(31, L"Text document")};
            const std::vector<FluentMenuItem> items{create, Item(1, L"Refresh")};
            auto track = [&](bool toggle = true, bool dropdown = false) {
                if (toggle) menu.SetToggleRect(anchor);
                probe.timed_out = false;
                SetTimer(owner, kToggleTimeout, 1500, nullptr);
                const int result = dropdown ? menu.TrackDropdown(anchor, items)
                                          : toggle ? menu.TrackToolbarPopup({300, 200}, items)
                                          : menu.TrackPopup({300, 200}, items);
                KillTimer(owner, kToggleTimeout);
                MSG replay{};
                while (PeekMessageW(&replay, owner, WM_MOUSEFIRST, WM_MOUSELAST, PM_REMOVE))
                    DispatchMessageW(&replay);
                Check(!probe.timed_out, "queued popup interaction completes without the watchdog");
                Check(!FluentMenuTestPeer::Retracts(menu), "toolbar dismissal mode resets before the next context popup");
                return result;
            };
            PostMessageW(owner, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 20));
            Check(track() == 0 && FluentMenuTestPeer::Hidden(menu) && probe.owner_presses == 0,
                "second press on the originating control closes without dispatching a reopening press");
            PostMessageW(owner, WM_LBUTTONDBLCLK, MK_LBUTTON, MAKELPARAM(30, 20));
            Check(track() == 0 && FluentMenuTestPeer::Hidden(menu) && probe.owner_presses == 0,
                "reopened popup also consumes a rapid second press delivered as double click");
            PostMessageW(owner, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 20));
            Check(track(false, true) == 0 && probe.owner_presses == 0,
                "ordinary dropdowns automatically toggle without caller registration");
            HWND child = CreateWindowExW(0, L"STATIC", L"toggle child", WS_CHILD, 10, 10, 50, 30,
                owner, nullptr, GetModuleHandleW(nullptr), nullptr);
            Check(child && SetWindowSubclass(child, ToggleOwnerProc, 93, reinterpret_cast<DWORD_PTR>(&probe)),
                "create a child control inside the dropdown toggle rectangle");
            PostMessageW(child, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(20, 10));
            Check(track(false, true) == 0 && probe.owner_presses == 0,
                "repeat clicks on child controls close without replaying a reopening press");
            DestroyWindow(child);
            PostMessageW(owner, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(90, 20));
            Check(track() == 0 && FluentMenuTestPeer::Hidden(menu) && probe.owner_presses == 1,
                "an outside press closes the popup and still reaches the other owner control");
            probe.saw_submenu = false;
            PostMessageW(FluentMenuTestPeer::Window(menu), WM_KEYDOWN, VK_RIGHT, 0);
            PostMessageW(owner, kObserveToggleSubmenu, 0, 0);
            PostMessageW(owner, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 20));
            Check(track() == 0 && probe.saw_submenu && FluentMenuTestPeer::Hidden(menu) && probe.owner_presses == 1,
                "pressing the originating control closes both the popup and its open submenu");
            probe.saw_submenu = false;
            PostMessageW(FluentMenuTestPeer::Window(menu), WM_KEYDOWN, VK_RIGHT, 0);
            PostMessageW(owner, kObserveToggleSubmenu, 1, 0);
            Check(track() == 31 && probe.saw_submenu && FluentMenuTestPeer::Hidden(menu),
                "submenu mouse selection still returns its command after repeated toggling");
            PostMessageW(owner, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 20));
            Check(track(false) == 0 && probe.owner_presses == 2,
                "the toggle anchor is cleared before an unrelated popup reuses the menu");
            RemoveWindowSubclass(owner, ToggleOwnerProc, 93);
            DestroyWindow(owner);
            CoUninitialize();
            return failures ? 1 : 0;
        }
        if (argc == 3 && (wcscmp(argv[1], L"--acrylic") == 0 ||
                         wcscmp(argv[1], L"--acrylic-transparent") == 0)) {
            const bool transparent = wcscmp(argv[1], L"--acrylic-transparent") == 0;
            HWND underlay = nullptr;
            if (transparent) {
                underlay = CreateWindowExW(WS_EX_NOACTIVATE, fixture_class.lpszClassName,
                    L"", WS_POPUP, 270, 170, 1000, 520, nullptr, nullptr,
                    GetModuleHandleW(nullptr), nullptr);
                SetWindowLongPtrW(underlay, GWLP_USERDATA, 1);
                SetWindowPos(underlay, HWND_TOPMOST, 270, 170, 1000, 520, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                UpdateWindow(underlay);
            }
            std::filesystem::create_directories(argv[2]);
            Check(SetWindowPos(owner, HWND_TOPMOST, 270, 170, 1000, 520,
                SWP_NOACTIVATE | SWP_SHOWWINDOW) != FALSE, "position the material fixture");
            UpdateWindow(owner);
            DwmFlush();
            RECT owner_rect{};
            GetWindowRect(owner, &owner_rect);
            compositor.Resize(1000, 520);
            auto* background = compositor.Dc();
            ComPtr<ID2D1SolidColorBrush> stripe_brush;
            background->CreateSolidColorBrush(D2D1::ColorF(0), &stripe_brush);
            background->BeginDraw();
            background->Clear(D2D1::ColorF(0, transparent ? 0.0f : 1.0f));
            for (int x = 0; !transparent && x < 1000; x += 100) {
                stripe_brush->SetColor(D2D1::ColorF(x % 200 ? 0x3CAAE1 : 0xDC5AA0));
                background->FillRectangle(D2D1::RectF(static_cast<float>(x), 0,
                    static_cast<float>(x + 100), 520), stripe_brush.get());
            }
            Check(SUCCEEDED(background->EndDraw()), "draw the composition-backed background fixture");
            compositor.Present();
            Check(compositor.CaptureFrame(), "capture the composed frame for the menu fallback");
            DwmFlush();
            if (transparent) {
                ComPtr<ID2D1Bitmap1> readback;
                const auto props = D2D1::BitmapProperties1(
                    D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                    compositor.FrameCopy()->GetPixelFormat(), 96, 96);
                D2D1_MAPPED_RECT mapped{};
                const bool readable = SUCCEEDED(background->CreateBitmap(D2D1::SizeU(1, 1),
                    nullptr, 0, props, &readback));
                const D2D1_RECT_U pixel{500, 250, 501, 251};
                const bool copied = readable && SUCCEEDED(readback->CopyFromBitmap(nullptr,
                    compositor.FrameCopy(), &pixel)) && SUCCEEDED(readback->Map(D2D1_MAP_OPTIONS_READ, &mapped));
                Check(copied && mapped.bits[3] == 0, "GPU frame omits the separately composed desktop background");
                if (copied) readback->Unmap();
            }
            HDC screen = GetDC(nullptr);
            COLORREF exposed = CLR_INVALID;
            for (int attempt = 0; attempt < 50; ++attempt) {
                DwmFlush();
                exposed = GetPixel(screen, owner_rect.right - 10, owner_rect.bottom - 10);
                if (exposed == RGB(60, 170, 225)) break;
                Sleep(10);
            }
            if (exposed != RGB(60, 170, 225)) std::printf("fixture pixel: 0x%08lX\n", exposed);
            Check(exposed == RGB(60, 170, 225),
                "material fixture is exposed for screen capture");
            ReleaseDC(nullptr, screen);
            ValidateRect(owner, nullptr);
            for (const float scale : {1.0f, 1.5f}) {
                for (const bool dark : {false, true}) {
                    FluentMenu menu;
                    Check(menu.Create(owner, &compositor, scale), "create acrylic popup");
                    menu.SetTopmost(true);
                    menu.SetTheme(dark, D2D1::ColorF(0.0f, 0.47f, 0.83f));
                    auto create = Item(186, L"新建"); create.live_update = true;
                    create.children = {Item(30, L"文件夹"), Item(31, L"文本文档"),
                        Item(8013, L"Microsoft Word 文档")};
                    Check(FluentMenuTestPeer::Begin(menu, {create, Item(1, L"刷新"), Item(2, L"属性")}),
                        "render acrylic foreground");
                    FluentMenuTestPeer::FullyVisible(menu);
                    FluentMenuTestPeer::Open(menu);
                    const bool fallback = !MenuBackdropSource::Enabled();
                    Check(FluentMenuTestPeer::Acrylic(menu) == !fallback &&
                        FluentMenuTestPeer::Acrylic(menu, true) == !fallback,
                        "parent and submenu use sampled acrylic or the requested opaque fallback");
                    Check(FluentMenuTestPeer::DesktopSample(menu) == !fallback,
                        "capture the composited background before showing either popup");
                    Check(FluentMenuTestPeer::CroppedSample(menu, scale) == !fallback,
                        "desktop sample is cropped to the popup and blur margin");
                    Check(FluentMenuTestPeer::SampleShowsThrough(menu) == !fallback,
                        "menu pixels retain background color variation only with acrylic");
                    DwmFlush(); Sleep(200);
                    HDC popup_screen = GetDC(nullptr);
                    Check(GetPixel(popup_screen, 350, 250) != RGB(220, 90, 160),
                        "the composited popup is visible above the patterned underlay");
                    ReleaseDC(nullptr, popup_screen);
                    const auto name = std::wstring(dark ? L"dark-" : L"light-") +
                        std::to_wstring(static_cast<int>(scale * 100)) + L".png";
                    Check(SaveScreen(std::filesystem::path(argv[2]) / name, owner_rect),
                        "capture composited menu and submenu over a patterned desktop fixture");
                    auto* captured = FluentMenuTestPeer::DesktopBitmap(menu);
                    create.children.push_back(Item(8014, L"Microsoft Excel 工作表"));
                    Check(menu.ReplaceItems({create, Item(1, L"刷新"), Item(2, L"属性")}) &&
                        FluentMenuTestPeer::DesktopBitmap(menu) == captured &&
                        FluentMenuTestPeer::SampleShowsThrough(menu) == !fallback,
                        "live submenu growth reuses the clean background instead of capturing its own pixels");
                    menu.Dismiss();
                    Check(!FluentMenuTestPeer::DesktopSample(menu) && !FluentMenuTestPeer::Acrylic(menu),
                        "dismissal releases desktop pixels and the cached plate");
                }
            }
            ShowWindow(owner, SW_HIDE);
            DestroyWindow(owner);
            if (underlay) DestroyWindow(underlay);
            Check(ForegroundBelongsToAnotherProcess(), "acrylic menus do not take foreground activation");
            CoUninitialize();
            return failures ? 1 : 0;
        } else if (argc == 2 && wcscmp(argv[1], L"--lifecycle") == 0) {
            FluentMenu menu;
            Check(menu.Create(owner, &compositor, 1), "create animation and dismissal host");
            auto create = Item(186, L"New"); create.live_update = true;
            create.children = {Item(30, L"Folder"), Item(31, L"File")};
            auto stable = Item(1, L"Open");
            Check(FluentMenuTestPeer::Begin(menu, {create, stable}), "start partial-alpha menu frame");
            FluentMenuTestPeer::Hover(menu);
            Check(FluentMenuTestPeer::Alpha(menu) == 64 && FluentMenuTestPeer::Offset(menu) == -8,
                "hover redraw preserves the fade and slide state");
            FluentMenuTestPeer::Open(menu);
            const int sub_y = FluentMenuTestPeer::SubY(menu);
            Check(FluentMenuTestPeer::SubOpen(menu) && FluentMenuTestPeer::Alpha(menu) == 64,
                "opening a flyout during fade-in does not force an opaque parent");
            FluentMenuTestPeer::Progress(menu);
            Check(FluentMenuTestPeer::SubY(menu) == sub_y + 5,
                "flyout follows the parent slide without losing its anchor");
            FluentMenuTestPeer::Scroll(menu, 24.0f);
            Check(FluentMenuTestPeer::SubY(menu) == sub_y + 5 - 24,
                "flyout follows its visible parent row after menu scrolling");
            FluentMenuTestPeer::Scroll(menu, 0.0f);
            create.children.push_back(Item(8012, L"Office document"));
            Check(menu.ReplaceItems({create, stable}) && FluentMenuTestPeer::SubOpen(menu) &&
                FluentMenuTestPeer::HasChildren(menu, 3) && FluentMenuTestPeer::Alpha(menu) == 160,
                "late templates refresh an open flyout without closing it or restarting opacity");
            FluentMenuTestPeer::PendingResult(menu, 31);
            menu.DismissForDeactivation(owner);
            menu.DismissForDeactivation(FluentMenuTestPeer::SubWindow(menu));
            Check(menu.IsOpen() && FluentMenuTestPeer::Result(menu) == 31,
                "owner and menu-internal focus transfers preserve popup and pending selection");
            menu.DismissForDeactivation(reinterpret_cast<HWND>(1));
            const auto check_dismissal = [&] {
                Check(FluentMenuTestPeer::Closing(menu) && FluentMenuTestPeer::Result(menu) == 0,
                    "external dismissal starts an exit transition and discards pending selection immediately");
                FluentMenuTestPeer::Step(menu, 70);
                Check(menu.IsOpen() && FluentMenuTestPeer::Alpha(menu) > 0 && FluentMenuTestPeer::Alpha(menu) < 160,
                    "external dismissal presents an intermediate fading frame");
                FluentMenuTestPeer::Step(menu, 150);
                Check(FluentMenuTestPeer::Hidden(menu), "parent and flyout hide after the exit transition");
            };
            check_dismissal();
            Check(FluentMenuTestPeer::Begin(menu, {create, stable}), "reopen menu for cancellation message");
            FluentMenuTestPeer::Open(menu);
            FluentMenuTestPeer::PendingResult(menu, 31);
            SendMessageW(FluentMenuTestPeer::Window(menu), WM_CANCELMODE, 0, 0);
            check_dismissal();
            Check(FluentMenuTestPeer::Begin(menu, {create, stable}), "reopen menu for application deactivation");
            FluentMenuTestPeer::Open(menu);
            FluentMenuTestPeer::PendingResult(menu, 31);
            SendMessageW(FluentMenuTestPeer::Window(menu), WM_ACTIVATEAPP, FALSE, 0);
            check_dismissal();
            Check(FluentMenuTestPeer::Begin(menu, {create, stable}), "reopen menu for successful command selection");
            FluentMenuTestPeer::ChooseRow(menu, 1);
            Check(FluentMenuTestPeer::Closing(menu) && FluentMenuTestPeer::Result(menu) == 1,
                "internal command selection fades out while preserving its returned command");
            SendMessageW(FluentMenuTestPeer::Window(menu), WM_CANCELMODE, 0, 0);
            Check(FluentMenuTestPeer::Result(menu) == 0,
                "external cancellation during the exit transition clears a pending selection");
            Check(FluentMenuTestPeer::Begin(menu, {create, stable}), "reopen menu for submenu command selection");
            FluentMenuTestPeer::Open(menu);
            FluentMenuTestPeer::ChooseSubRow(menu, 1);
            Check(FluentMenuTestPeer::Closing(menu) && FluentMenuTestPeer::Result(menu) == 31,
                "submenu window mouse coordinates select the expected command");
            FluentMenuTestPeer::Step(menu, 150);
            Check(FluentMenuTestPeer::Hidden(menu), "submenu and parent hide together after selection fade");
            DestroyWindow(owner);
            Check(ForegroundBelongsToAnotherProcess(), "menu lifecycle does not take foreground activation");
            CoUninitialize();
            return failures ? 1 : 0;
        }
        const auto long_item = Item(2,
            L"使用 Microsoft 画图进行编辑，带有很长文件名称的 Explorer 操作测试.png");
        for (const float scale : {1.0f, 1.25f, 1.5f}) {
            compositor.RecreateTextFormats(scale);
            FluentMenuModel model;
            auto inline_item = Item(3, L"Long filename in compact search column.txt");
            inline_item.shortcut = L"C:\\Search";
            inline_item.shortcut_inline = true;
            auto explicit_tip = long_item;
            explicit_tip.tooltip = L"Explicit command explanation";
            auto shortcut_item = long_item;
            shortcut_item.shortcut = L"Ctrl+Shift+E";
            auto swatches = long_item;
            swatches.quick_swatches.push_back({5, D2D1::ColorF(1, 0, 0)});
            model.SetItems({Item(1, L"打开"), long_item, inline_item, explicit_tip, shortcut_item, swatches});
            model.Layout(compositor.DwriteFactory(), scale);
            Check(model.WidthPx() <= static_cast<int>(std::ceil(320 * scale)),
                "long menu verbs retain the compact width cap");
            Check(!model.LabelTruncated(0) && model.TooltipText(0).empty(),
                "short labels do not gain a redundant tooltip");
            Check(model.LabelTruncated(1) && model.TooltipText(1) == long_item.text,
                "clamped label exposes its full Unicode text");
            Check(model.LabelTruncated(2) && model.TooltipText(2) == inline_item.text,
                "inline search column exposes its truncated filename");
            Check(model.TooltipText(3) == explicit_tip.tooltip,
                "explicit command tooltip takes precedence");
            Check(model.LabelTruncated(4), "shortcut chrome is reserved before checking labels");
            Check(!model.LabelTruncated(5), "swatch strip is not treated as a label");
            Check(!model.LabelTruncated(-1) && model.TooltipText(999).empty(),
                "invalid rows have no tooltip");
            const int fixed_width = model.WidthPx(), fixed_count = model.Count();
            Check(model.UpdateCommandState(2, L"Undo", false) && model.At(1)->text == L"Undo" &&
                !model.At(1)->enabled && model.Count() == fixed_count,
                "invalidated undo command changes its label and enabled state without leaving stale delete text");
            model.Layout(compositor.DwriteFactory(), scale, static_cast<float>(fixed_width));
            Check(model.WidthPx() == fixed_width && model.Count() == fixed_count && model.TooltipText(1).empty(),
                "live undo refresh preserves menu geometry and clears its obsolete tooltip");
            Check(!model.UpdateCommandState(999, L"Absent", false), "updating absent commands cannot add popup rows");
            model.SetItems({Item(1, L"Open")});
            Check(!model.LabelTruncated(0), "replacing rows clears previous truncation state");
            model.Layout(compositor.DwriteFactory(), scale);
            Check(!model.LabelTruncated(0), "relayout clears old long-label results");

            if (argc == 2) {
                std::filesystem::create_directories(argv[1]);
                FluentMenu menu;
                Check(menu.Create(owner, &compositor, scale), "create snapshot menu");
                auto submenu = long_item;
                submenu.children.push_back(Item(6, L"Open"));
                auto badge = long_item;
                badge.badge_text = L"提示";
                auto rename = Item(4, L"重命名"); rename.glyph = L"\xE8AC";
                auto actions = Item(0, L"");
                actions.quick_swatches.push_back({5, {}, false, false, L"\xE8AC"});
                for (const bool dark : {false, true}) {
                    menu.SetTheme(dark, D2D1::ColorF(0.0f, 0.47f, 0.83f));
                    const auto filename = std::wstring(L"menu_text_") +
                        std::to_wstring(static_cast<int>(scale * 100)) +
                        (dark ? L"_dark.png" : L"_light.png");
                    const auto output = std::filesystem::path(argv[1]) / filename;
                    Check(menu.SaveDebugSnapshot(output.c_str(),
                        {Item(1, L"使用 Microsoft 画图进行编辑"), long_item, shortcut_item,
                         inline_item, submenu, badge, rename, actions}, 1), "save menu text visual evidence");
                }
            }
        }
    }
    DestroyWindow(owner);
    Check(ForegroundBelongsToAnotherProcess(), "menu tests do not take foreground activation");
    CoUninitialize();
    return failures ? 1 : 0;
}
