// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../ui/ui_renderer.h"
#include "../ui/tooltip_layout.h"
#include "../ui/ui_renderer_internal.h"
#include "animation_snapshot.h"
#include <cstdio>

namespace pulse::ui {
struct TooltipMotionUiTest {
    static bool RunLayout(Compositor& compositor, const std::filesystem::path& root) {
        bool passed = true;
        std::wstring scenario = L"motion";
        const auto check = [&](bool ok, const char* label) {
            if (!ok) {
                std::printf("[FAIL] tooltip %ls: %s\n", scenario.c_str(), label);
                passed = false;
            }
        };
        CheckMotion(check);
        MainRenderer renderer;
        renderer.SetCompositor(&compositor);
        renderer.motion_enabled_ = false;
        for (float scale : {1.0f, 1.5f, 2.0f}) {
            renderer.SetScale(scale);
            compositor.RecreateTextFormats(scale);
            const auto percent = std::to_wstring(static_cast<int>(scale * 100));
            for (int width : {380, 1100}) {
                const auto rect = D2D1::RectF(0, 0, width * scale, 560 * scale);
                compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
                WindowViewModel vm;
                vm.tooltip_text = L"C:\\Documents\\项目资料\\A very long folder name\\Another long folder name\\报告与附件.txt\n"
                    L"文件大小：123 MB\n修改时间：2026-11-13 10:30\n拖动卡片可移动暂存文件。";
                vm.tooltip_x = rect.right - 12 * scale;
                vm.tooltip_y = rect.bottom - 12 * scale;
                vm.hover_region = HitTestResult::TrayCard;
                const auto size = std::to_wstring(width) + L"-" + percent;
                for (bool status : {false, true}) {
                    scenario = (status ? L"status-" : L"layout-") + size;
                    ComPtr<IDWriteTextLayout> layout;
                    const auto bounds = MakeTooltipLayout(compositor.DwriteFactory(), compositor.SmallFormat(),
                        vm.tooltip_text, scale, rect, vm.tooltip_x, vm.tooltip_y, 32 * scale, status, &layout);
                    DWRITE_TEXT_METRICS metrics{};
                    check(layout.get() && SUCCEEDED(layout->GetMetrics(&metrics)), "measure multiline tooltip layout");
                    check(bounds.left >= 8 * scale && bounds.right <= rect.right - 8 * scale &&
                        bounds.top >= 8 * scale && bounds.bottom <= rect.bottom - 8 * scale,
                        "tooltip stays within narrow and high-DPI window bounds");
                    check(metrics.lineCount >= 4 && metrics.height <= bounds.bottom - bounds.top - 12 * scale + 1,
                        "all wrapped tooltip lines fit the measured surface");
                    if (status) check(bounds.bottom <= rect.bottom - 40 * scale,
                                      "status tooltip remains above the status bar");
                }
                {
                    scenario = L"oversized-" + size;
                    ComPtr<IDWriteTextLayout> layout;
                    const auto bounds = MakeTooltipLayout(compositor.DwriteFactory(), compositor.SmallFormat(),
                        std::wstring(3000, L'长'), scale, rect, vm.tooltip_x, vm.tooltip_y, 0, false, &layout);
                    DWRITE_TRIMMING trimming{}; ComPtr<IDWriteInlineObject> sign;
                    check(layout.get() && SUCCEEDED(layout->GetTrimming(&trimming, &sign)) && sign.get() &&
                        trimming.granularity == DWRITE_TRIMMING_GRANULARITY_CHARACTER &&
                        bounds.bottom <= rect.bottom - 8 * scale &&
                        layout->GetMaxHeight() <= rect.bottom - 28 * scale,
                        "oversized unbroken tooltip is window-bounded with an explicit ellipsis");
                }
                for (bool dark : {false, true}) {
                    scenario = (dark ? L"dark-" : L"light-") + size + L"-tooltip.png";
                    vm.tooltip_x = rect.right - 12 * scale;
                    vm.tooltip_y = rect.bottom - 12 * scale;
                    auto* dc = compositor.Dc();
                    const auto theme = MakeTheme(dark, HexColor(0x0078D4));
                    dc->BeginDraw(); dc->Clear(theme.bg);
                    renderer.DrawTooltip(TooltipTarget::FromWindow(vm), rect, theme, 0);
                    check(SUCCEEDED(dc->EndDraw()), "draw wrapped tooltip with production renderer");
                    check(WriteAnimationSnapshot(compositor, root / scenario), "capture wrapped tooltip");
                    ComPtr<IDWriteTextLayout> previous;
                    if (renderer.tooltip_layout_.get()) renderer.tooltip_layout_->QueryInterface(IID_PPV_ARGS(&previous));
                    vm.tooltip_x = vm.tooltip_y = 0;
                    dc->BeginDraw();
                    renderer.DrawTooltip(TooltipTarget::FromWindow(vm), rect, theme, 1);
                    check(SUCCEEDED(dc->EndDraw()) && previous.get() && previous.get() == renderer.tooltip_layout_.get() &&
                        renderer.tooltip_bounds_.top == 18.0f * scale && renderer.tooltip_bounds_.left <= 12.0f * scale,
                        "pointer movement repositions the same wrapped layout without restarting the tooltip");
                }
            }
            for (bool dark : {false, true}) {
                scenario = (dark ? L"dark-" : L"light-") + percent + L"-staging.png";
                // A remove badge dismisses a staged reference and uses a neutral hover.
                const auto rect = D2D1::RectF(0, 0, 380 * scale, 560 * scale);
                compositor.Resize(static_cast<UINT>(rect.right), static_cast<UINT>(rect.bottom));
                WindowViewModel vm; vm.dark = dark;
                TrayCardView card; card.name = L"项目报告.txt"; card.folder = L"C:\\Documents\\项目资料";
                card.hover = 1; vm.tray_deck.cards.push_back(card);
                vm.tray_deck.live_count = vm.tray_deck.total_count = vm.tray_deck.batch_count = 1;
                vm.hover_region = HitTestResult::TrayItemRemove;
                auto* dc = compositor.Dc(); const auto theme = MakeTheme(dark, HexColor(0x0078D4));
                dc->BeginDraw(); dc->Clear(theme.bg); renderer.DrawTrayDeck(vm, rect, theme);
                check(SUCCEEDED(dc->EndDraw()), "draw neutral staging remove badge");
                check(WriteAnimationSnapshot(compositor, root / scenario), "capture compact staging typography and remove badge");
            }
        }
        renderer.SetCompositor(nullptr);
        if (passed) std::puts("[PASS] tooltip motion, layout and rendering at three DPI scales in both themes");
        return passed;
    }

    static void CheckMotion(const auto& check) {
        MainRenderer renderer;
        WindowViewModel vm;
        const auto tick = [&](uint64_t now, bool animate = true) {
            renderer.surface_animating_ = false;
            renderer.UpdateTooltipAnimation(TooltipTarget::FromWindow(vm), now, animate);
        };
        tick(1000);
        check(renderer.tooltip_text_.empty() && !renderer.SurfaceAnimating(),
            "empty tooltip starts without scheduling animation frames");
        vm.tooltip_text = L"First tooltip";
        vm.tooltip_x = 100;
        vm.tooltip_y = 200;
        vm.hover_region = HitTestResult::StatusBarCancelSearch;
        vm.hover_control_index = 1;
        tick(1100);
        check(renderer.tooltip_text_ == vm.tooltip_text && renderer.tooltip_transition_.value == 0 &&
            renderer.SurfaceAnimating(), "first tooltip starts at zero opacity and requests another frame");
        tick(1150);
        check(renderer.tooltip_transition_.value > 0 && renderer.tooltip_transition_.value < 1 &&
            renderer.SurfaceAnimating(), "tooltip has a visible intermediate fade-in frame");
        tick(1200);
        check(renderer.tooltip_transition_.value == 1 && !renderer.SurfaceAnimating(),
            "tooltip fade-in settles and releases animation scheduling");
        vm.tooltip_text.clear();
        vm.tooltip_x = 700;
        vm.tooltip_y = 800;
        vm.hover_region = 0;
        tick(1250);
        check(renderer.tooltip_transition_.value == 1 && renderer.tooltip_text_ == L"First tooltip" &&
            renderer.tooltip_x_ == 100 && renderer.tooltip_y_ == 200 &&
            renderer.tooltip_hover_region_ == HitTestResult::StatusBarCancelSearch && renderer.SurfaceAnimating(),
            "cleared tooltip retains its label, placement and status anchor while fading out");
        tick(1310);
        check(renderer.tooltip_transition_.value > 0 && renderer.tooltip_transition_.value < 1,
            "tooltip has a visible intermediate fade-out frame");
        tick(1370);
        check(renderer.tooltip_text_.empty() && renderer.tooltip_transition_.value == 0 &&
            !renderer.SurfaceAnimating(), "completed fade-out clears retained text and scheduling");
        vm.tooltip_text = L"Second tooltip";
        tick(1400);
        tick(1500);
        vm.tooltip_text = L"Replacement tooltip";
        tick(1510);
        check(renderer.tooltip_text_ == L"Replacement tooltip" && renderer.tooltip_transition_.value == 0 &&
            renderer.SurfaceAnimating(), "changing targets replaces old text before fading in its replacement");
        tick(1560);
        vm.hover_control_index = 2;
        tick(1561);
        check(renderer.tooltip_transition_.value == 0 && renderer.SurfaceAnimating(),
            "equal labels on different controls start a new tooltip instead of inheriting the old one");
        tick(1661);
        vm.tooltip_text.clear();
        tick(1700);
        tick(1760);
        const float fading = renderer.tooltip_transition_.value;
        vm.tooltip_text = L"Replacement tooltip";
        tick(1760);
        check(renderer.tooltip_transition_.value == fading && renderer.SurfaceAnimating(),
            "returning to the same tooltip reverses fade-out from its current opacity");
        tick(1790);
        const float entering = renderer.tooltip_transition_.value;
        vm.tooltip_text.clear();
        tick(1790);
        check(entering > fading && entering < 1 && renderer.tooltip_transition_.value == entering &&
            renderer.SurfaceAnimating(), "dismissing an entering tooltip reverses without an opacity jump");
        vm.tooltip_text = L"Replacement tooltip";
        tick(1790);
        tick(1800, false);
        check(renderer.tooltip_transition_.value == 1 && !renderer.SurfaceAnimating(),
            "disabled motion and high-contrast gate snap tooltip visibility immediately");
        vm.tooltip_text.clear();
        tick(1801, false);
        check(renderer.tooltip_text_.empty() && !renderer.SurfaceAnimating(),
            "disabled motion clears tooltip text immediately on dismissal");
        vm.tooltip_text = L"Suppressed tooltip";
        tick(1900, false);
        vm.change_popover.visible = true;
        tick(1901);
        check(renderer.tooltip_text_.empty() && !renderer.SurfaceAnimating(),
            "popover suppresses retained tooltip immediately");
        vm.change_popover.visible = false;
        tick(2000, false);
        vm.tab_drag_index = 0;
        tick(2001);
        check(renderer.tooltip_text_.empty() && !renderer.SurfaceAnimating(),
            "dragging immediately drops tooltip visuals and their animation work");
    }
};
} // namespace pulse::ui
