// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "edit_host.h"
#include "../common/localization.h"
// fluent_menu.cpp — See fluent_menu.h for the contract.
#include "fluent_menu.h"
#include "toolbar_icons.h"
#include "animation_clock.h"
#include "FluentTokens.h"
#include "lumatext_renderer.h"
#include "typography.h"
#include "../common/windows_compat.h"

#include <windowsx.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <wincodec.h>
#include <d2d1effects.h>
#include <algorithm>
#include <cmath>
#include <cstring>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "uxtheme.lib")

namespace pulse::ui {

namespace {

// d2d1.lib does not export the effect CLSIDs; define the shadow one locally.
// (CLSID_D2D1Shadow from d2d1effects.h.)
constexpr GUID kShadowEffectClsid = { 0xC67EA361, 0x1863, 0x4e69,
    { 0x89, 0xDB, 0x69, 0x5D, 0x3E, 0x9D, 0x5B, 0x53 } };

constexpr UINT_PTR kAnimTimer = 1;
constexpr wchar_t kMenuClass[] = L"PulseFluentMenu";

float MeasureWidth(Compositor* compositor, IDWriteFactory2* dwrite, IDWriteTextFormat* format,
                   const std::wstring& text) {
    return compositor ? typography::MeasureLine(compositor, format, text)
                      : typography::MeasureAdvance(dwrite, format, text);
}

// Icon-button strips (glyph swatches) need wider slots and hit targets than
// the tag color dots that share the quick_swatches mechanism.
bool SwatchStripHasGlyphs(const FluentMenuItem& it) {
    for (const auto& s : it.quick_swatches)
        if (!s.glyph.empty()) return true;
    return false;
}

float SwatchSpacingDip(const FluentMenuItem& it) {
    return SwatchStripHasGlyphs(it) ? 44.0f : 28.0f;
}

float SwatchHitRadiusDip(const FluentMenuItem& it) {
    return SwatchStripHasGlyphs(it) ? 20.0f : 13.0f;
}

constexpr float kChoiceHeaderDip = 26.0f;
constexpr float kChoiceSliderHeightDip = 83.0f;
constexpr float kMenuEnterMs = 200.0f;
constexpr float kMenuExitMs = 140.0f;

D2D1_RECT_F ChoiceTile(D2D1_RECT_F row, int index, int count, float scale) {
    const float edge = 12.0f * scale;
    const float gap = 6.0f * scale;
    const float width = (row.right - row.left - 2 * edge - (count - 1) * gap) / count;
    const float left = row.left + edge + index * (width + gap);
    return {left, row.top + kChoiceHeaderDip * scale, left + width, row.bottom - 6.0f * scale};
}

float SliderStepX(D2D1_RECT_F row, int index, int count, float scale) {
    const float inset = 26.0f * scale;
    return row.left + inset + (row.right - row.left - 2 * inset) * index / (count - 1);
}

void DrawChoices(fluent::Painter& painter, Compositor& compositor, const Theme& theme,
                 const FluentMenuItem& item, D2D1_RECT_F row, int hover, float scale, bool high_contrast) {
    constexpr auto center = fluent::HorizontalAlignment::Center;
    const auto tint = high_contrast ? theme.text_selected : theme.accent_ink;
    const int count = static_cast<int>(item.choices.size());
    painter.DrawText(item.text, {row.left + 12 * scale, row.top, row.right, row.top + kChoiceHeaderDip * scale},
        compositor.HeaderFormat(), theme.text);
    if (item.choice_slider) {
        const float y = row.top + 39 * scale;
        const float first = SliderStepX(row, 0, count, scale);
        const float last = SliderStepX(row, count - 1, count, scale);
        const float thumb = SliderStepX(row, item.selected_choice, count, scale);
        painter.FillRoundedRect({first, y - 2 * scale, last, y + 2 * scale}, 2 * scale, theme.text_disabled);
        painter.FillRoundedRect({first, y - 2 * scale, thumb, y + 2 * scale}, 2 * scale, theme.accent);
        for (int i = 0; i < count; ++i) {
            const float x = SliderStepX(row, i, count, scale);
            const float icon_y = row.top + 65 * scale;
            painter.FillRoundedRect({x - scale, y + 7 * scale, x + scale, y + 9 * scale},
                scale, theme.text_secondary);
            const auto& choice = item.choices[static_cast<size_t>(i)];
            const bool selected = i == item.selected_choice;
            const int resource = selected && choice.selected_icon_resource
                ? choice.selected_icon_resource : choice.icon_resource;
            const auto ink = selected && !high_contrast ? theme.accent_ink : theme.text;
            const float radius = 14 * scale;
            if (resource && painter.DrawSvgResource(resource,
                    {x - radius, icon_y - radius, x + radius, icon_y + radius}, &ink, {28, 28})) continue;
            const float half = (4.0f + 2.0f * i) * scale;
            const D2D1_RECT_F marker{x - half, icon_y - half, x + half, icon_y + half};
            if (selected)
                painter.FillRoundedRect(marker, 2 * scale, ink);
            else
                painter.StrokeRoundedRect(marker, 2 * scale, ink);
        }
        const float radius = (hover >= 0 ? 9.0f : 8.0f) * scale;
        const D2D1_RECT_F handle{thumb - radius, y - radius, thumb + radius, y + radius};
        painter.FillRoundedRect(handle, radius, theme.surface_flyout);
        painter.StrokeRoundedRect(handle, radius, theme.accent, 2 * scale);
        const float core = 4 * scale;
        painter.FillRoundedRect({thumb - core, y - core, thumb + core, y + core}, core, theme.accent);
        return;
    }
    for (int i = 0; i < count; ++i) {
        const auto bounds = ChoiceTile(row, i, count, scale);
        const bool selected = i == item.selected_choice;
        const bool highlighted = selected || i == hover;
        if (highlighted)
            painter.FillRoundedRect(bounds, theme.radius_control * scale,
                selected ? theme.fill_selected : theme.fill_hover);
        if (i == hover && high_contrast)
            painter.StrokeRoundedRect(bounds, theme.radius_control * scale, theme.text_selected);
        const auto ink = (high_contrast && highlighted) || selected ? tint : theme.text;
        const auto& choice = item.choices[static_cast<size_t>(i)];
        painter.DrawGlyph(choice.glyph, {bounds.left, bounds.top + 3 * scale, bounds.right, bounds.top + 35 * scale},
            ink, high_contrast, 28.0f);
        painter.DrawText(choice.text, {bounds.left, bounds.top + 34 * scale, bounds.right, bounds.bottom},
            compositor.SmallFormat(), ink, center);
    }
}

ComPtr<IDWriteTextFormat> MakeFormat(IDWriteFactory2* dwrite, float size) {
    ComPtr<IDWriteTextFormat> fmt;
    if (!dwrite) return fmt;
    typography::CreateTextFormat(dwrite,
        {typography::FontRole::Text, size, DWRITE_FONT_WEIGHT_NORMAL}, &fmt);
    return fmt;
}

} // namespace

// ---------------------------------------------------------------------------
// FluentMenuModel
// ---------------------------------------------------------------------------
void FluentMenuModel::SetItems(std::vector<FluentMenuItem> items) {
    items_ = std::move(items);
    label_truncated_.clear();
    slider_reveal_ = -1.0f;
}

namespace {

bool DisplayEqualItem(const FluentMenuItem& a, const FluentMenuItem& b,
                      bool compare_separator = true) {
    if (a.text != b.text ||
        a.active_choice != b.active_choice ||
        a.selected_choice != b.selected_choice || a.choice_slider != b.choice_slider || a.choices != b.choices ||
        (a.choice_slider && a.enabled != b.enabled) ||
        a.toggle != b.toggle || a.secondary != b.secondary || a.checked != b.checked ||
        a.shortcut_inline != b.shortcut_inline || a.shortcut != b.shortcut ||
        (compare_separator && a.separator_after != b.separator_after) || a.tooltip != b.tooltip ||
        (a.trailing_command != 0) != (b.trailing_command != 0) ||
        a.children.size() != b.children.size() ||
        a.quick_swatches.size() != b.quick_swatches.size())
        return false;
    for (size_t i = 0; i < a.children.size(); ++i) {
        if (!DisplayEqualItem(a.children[i], b.children[i])) return false;
    }
    return true;
}

void PatchItemCommands(FluentMenuItem& dest, const FluentMenuItem& src) {
    dest.command = src.command;
    dest.enabled = src.enabled;
    dest.trailing_command = src.trailing_command;
    const size_t n = (std::min)(dest.children.size(), src.children.size());
    for (size_t i = 0; i < n; ++i)
        PatchItemCommands(dest.children[i], src.children[i]);
    const size_t ns = (std::min)(dest.quick_swatches.size(), src.quick_swatches.size());
    for (size_t i = 0; i < ns; ++i)
        dest.quick_swatches[i].command = src.quick_swatches[i].command;
}

} // namespace

bool FluentMenuModel::PatchCommands(const std::vector<FluentMenuItem>& src) {
    if (items_.size() != src.size()) return false;
    for (size_t i = 0; i < items_.size(); ++i)
        if (!DisplayEqualItem(items_[i], src[i])) return false;
    for (size_t i = 0; i < items_.size(); ++i)
        PatchItemCommands(items_[i], src[i]);
    return true;
}

bool FluentMenuModel::ReplaceLiveItems(const std::vector<FluentMenuItem>& src) {
    const auto equal_stable = [&](size_t index) {
        if (index >= src.size() || src[index].live_update) return false;
        // Removing an empty async suffix also removes its preceding separator.
        // It must not prevent publication of the completed query.
        const auto live_suffix = [index](const auto& items) {
            return std::all_of(items.begin() + index + 1, items.end(),
                [](const auto& item) { return item.live_update; });
        };
        return DisplayEqualItem(items_[index], src[index],
            !(live_suffix(items_) && live_suffix(src)));
    };
    size_t stable = 0;
    while (stable < items_.size() && !items_[stable].live_update) {
        if (!equal_stable(stable)) return false;
        ++stable;
    }
    for (size_t i = stable; i < items_.size(); ++i) {
        if (items_[i].live_update) continue;
        if (!equal_stable(i)) return false;
    }
    for (size_t i = stable; i < src.size(); ++i) {
        if (src[i].live_update) continue;
        if (i >= items_.size() || items_[i].live_update || !equal_stable(i)) return false;
    }
    SetItems(src);
    return true;
}

bool FluentMenuModel::UpdateCommandState(int command, const std::wstring& text, bool enabled) {
    bool changed = false;
    const auto update = [&](auto&& self, std::vector<FluentMenuItem>& items) -> void {
        for (auto& item : items) {
            if (item.command == command && (item.text != text || item.enabled != enabled)) {
                item.text = text;
                item.enabled = enabled;
                changed = true;
            }
            self(self, item.children);
        }
    };
    update(update, items_);
    if (changed) label_truncated_.clear();
    return changed;
}

void FluentMenuModel::Layout(IDWriteFactory2* dwrite, float scale, float min_width_px,
                             Compositor* compositor) {
    scale_ = std::max(0.25f, scale);
    row_h_ = 36.0f * scale_;     // theme.row_menu
    pad_v_ = 4.0f * scale_;
    sep_h_ = fluent::kMenuSeparatorHeight * scale_;

    auto body = MakeFormat(dwrite, 14.0f * scale_);
    auto caption = MakeFormat(dwrite, 12.0f * scale_);

    // Must match DrawMenuItem: inset 6, content pad 10, icon 20, gap 8, pad 10, inset 6.
    const float inset = 6.0f * scale_;
    const float content_pad = 10.0f * scale_;
    const float icon_w = 20.0f * scale_;
    const float icon_gap = 8.0f * scale_;
    const float left_chrome = inset + content_pad + icon_w + icon_gap;
    const float right_chrome = content_pad + inset;
    const float shortcut_gap = 24.0f * scale_;

    inline_label_width_ = 0.0f;
    float content_w = 160.0f * scale_;
    float choice_width = 0.0f;
    for (const auto& it : items_) {
        if (!it.choices.empty() && !it.choice_slider) {
            float cell = 59.0f * scale_;
            for (const auto& choice : it.choices)
                cell = std::max(cell, MeasureWidth(compositor, dwrite, caption.get(), choice.text) + 12 * scale_);
            choice_width = std::max(choice_width, 24 * scale_ + cell * static_cast<float>(it.choices.size()) +
                6 * scale_ * static_cast<float>(it.choices.size() - 1));
        }
        const float radio_col = it.radio_group ? 12.0f * scale_ : 0.0f;
        const float text_w = std::ceil(MeasureWidth(compositor, dwrite, body.get(), it.text) + 2.0f * scale_);
        if (it.shortcut_inline && !it.shortcut.empty())
            inline_label_width_ = std::max(inline_label_width_, text_w);
        float w = radio_col + left_chrome + text_w + right_chrome;
        if (it.trailing_command) w += 32.0f * scale_;
        if (it.toggle) w += 52.0f * scale_;
        if (!it.children.empty()) {
            w += 26.0f * scale_; // 22px chevron column + 4px gap
        } else if (!it.badge_text.empty()) {
            w += shortcut_gap + MeasureWidth(compositor, dwrite, caption.get(), it.badge_text) + 14.0f * scale_;
        } else if (!it.shortcut.empty()) {
            // DrawMenuItem reserves at least 80 DIP for the label beside a shortcut.
            if (!it.shortcut_inline)
                w = std::max(w, radio_col + left_chrome + 80.0f * scale_ + right_chrome);
            w += shortcut_gap + MeasureWidth(compositor, dwrite, caption.get(), it.shortcut);
        }
        if (!it.quick_swatches.empty())
            w = (std::max)(w, (32.0f + SwatchSpacingDip(it) *
                               static_cast<float>(it.quick_swatches.size())) * scale_);
        content_w = (std::max)(content_w, w);
    }
    // Context menus stay compact; a long undo/file name ellipsizes instead of
    // stretching the flyout. Command palette passes a larger min_width_px.
    const float minimum = std::max(min_width_px, choice_width);
    const float max_w = std::max(minimum, 320.0f * scale_);
    width_ = (int)std::ceil(std::clamp(content_w, minimum, max_w));

    const float inline_space = std::max(0.0f, static_cast<float>(width_) -
        left_chrome - right_chrome - shortcut_gap);
    inline_label_width_ = std::min({inline_label_width_, 240.0f * scale_, inline_space * 0.4f});

    label_truncated_.assign(items_.size(), false);
    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& it = items_[i];
        if (!it.quick_swatches.empty() || !it.choices.empty()) continue;
        // Mirror DrawMenuItem's label rectangle, including its inline column.
        float available = width_ - left_chrome - right_chrome;
        if (it.radio_group) available -= 6.0f * scale_;
        if (it.trailing_command) available -= 32.0f * scale_;
        if (it.toggle) available -= 52.0f * scale_;
        if (!it.children.empty()) {
            available -= 26.0f * scale_;
        } else if (!it.badge_text.empty()) {
            available -= std::max(28.0f * scale_,
                std::ceil(MeasureWidth(compositor, dwrite, caption.get(), it.badge_text)) + 14.0f * scale_) + 8.0f * scale_;
        } else if (!it.shortcut.empty()) {
            if (it.shortcut_inline) {
                const float gap = std::min(24.0f * scale_, std::max(0.0f, available) * 0.25f);
                available = std::min(inline_label_width_, std::max(0.0f, available - gap));
            } else {
                const float max_shortcut = std::max(24.0f * scale_, available - 88.0f * scale_);
                available -= std::clamp(MeasureWidth(compositor, dwrite, caption.get(), it.shortcut) + 4.0f * scale_,
                    24.0f * scale_, max_shortcut) + 8.0f * scale_;
            }
        }
        label_truncated_[i] = MeasureWidth(compositor, dwrite, body.get(), it.text) > std::max(0.0f, available) + 0.5f;
    }

    height_ = static_cast<int>(std::ceil(RowTopPx(Count()) + pad_v_));
}

const FluentMenuItem* FluentMenuModel::At(int i) const {
    return (i >= 0 && i < (int)items_.size()) ? &items_[i] : nullptr;
}

bool FluentMenuModel::LabelTruncated(int i) const {
    return i >= 0 && static_cast<size_t>(i) < label_truncated_.size() && label_truncated_[i];
}

std::wstring FluentMenuModel::TooltipText(int i) const {
    const auto* item = At(i);
    if (!item) return {};
    if (!item->tooltip.empty()) return item->tooltip;
    return LabelTruncated(i) ? item->text : std::wstring{};
}

float FluentMenuModel::RowHeightPx(int row) const {
    const auto* item = At(row);
    if (!item || item->choices.empty()) return row_h_;
    if (!item->choice_slider) return 88.0f * scale_;
    const float progress = slider_reveal_ >= 0.0f ? slider_reveal_ : item->enabled ? 1.0f : 0.0f;
    return kChoiceSliderHeightDip * scale_ * progress;
}

void FluentMenuModel::SetSliderReveal(float progress) {
    slider_reveal_ = progress;
    height_ = static_cast<int>(std::ceil(RowTopPx(Count()) + pad_v_));
}

float FluentMenuModel::RowTopPx(int i) const {
    float y = pad_v_;
    for (int k = 0; k < i && k < (int)items_.size(); ++k) {
        y += RowHeightPx(k);
        if (items_[k].separator_after) y += sep_h_;
    }
    return y;
}

int FluentMenuModel::HitTestRow(float y_px) const {
    float y = pad_v_;
    for (int i = 0; i < (int)items_.size(); ++i) {
        const float height = RowHeightPx(i);
        if (y_px >= y && y_px < y + height)
            return !items_[i].choices.empty() && y_px < y + kChoiceHeaderDip * scale_ ? -1 : i;
        y += height;
        if (items_[i].separator_after) {
            if (y_px >= y && y_px < y + sep_h_) return -1; // dead zone
            y += sep_h_;
        }
    }
    return -1;
}

int FluentMenuModel::NextEnabled(int from, int dir) const {
    if (items_.empty()) return -1;
    int n = (int)items_.size();
    int i = from;
    for (int step = 0; step < n; ++step) {
        i += dir > 0 ? 1 : -1;
        if (i < 0) i = n - 1;
        if (i >= n) i = 0;
        if (items_[i].enabled) return i;
    }
    return -1;
}

// ---------------------------------------------------------------------------
// FluentMenu window
// ---------------------------------------------------------------------------
FluentMenu::~FluentMenu() {
    frame_scheduler_.Cancel();
    if (tooltip_) DestroyWindow(tooltip_);
    HideFilterEdit();
    if (edit_) {
        DestroyWindow(edit_);
        edit_ = nullptr;
    }
    if (edit_font_) { DeleteObject(edit_font_); edit_font_ = nullptr; }
    if (edit_brush_) { DeleteObject(edit_brush_); edit_brush_ = nullptr; }
    open_flyouts_ = 0;
    flyouts_.clear();
    if (hwnd_) DestroyWindow(hwnd_);
    if (surf_.dib) DeleteObject(surf_.dib);
    if (surf_.mem_dc) DeleteDC(surf_.mem_dc);

}

bool FluentMenu::Create(HWND owner, Compositor* compositor, float scale) {
    owner_ = owner;
    compositor_ = compositor;
    scale_ = scale;
    painter_.SetCompositor(compositor);
    painter_.SetScale(scale);
    return EnsureWindow();
}

void FluentMenu::SetScale(float scale) {
    if (scale <= 0.0f || scale_ == scale) return;
    scale_ = scale;
    painter_.SetScale(scale_);
    // The edit survives popup invocations, while its font is measured in pixels.
    if (edit_) SendMessageW(edit_, WM_SETFONT, 0, FALSE);
    if (edit_font_) { DeleteObject(edit_font_); edit_font_ = nullptr; }
}

void FluentMenu::SetTheme(bool dark, D2D1_COLOR_F accent) {
    if (dark_ != dark && edit_brush_) { DeleteObject(edit_brush_); edit_brush_ = nullptr; }
    dark_ = dark;
    accent_ = accent;
}

bool FluentMenu::EnsureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MenuWndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kMenuClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    if (!GetClassInfoExW(inst, kMenuClass, &wc)) RegisterClassExW(&wc);
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                            kMenuClass, L"PulseMenu", WS_POPUP,
                            0, 0, 10, 10, owner_, nullptr, inst, this);
    return hwnd_ != nullptr;
}

LRESULT CALLBACK FluentMenu::MenuWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<FluentMenu*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<FluentMenu*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
    if (msg == EditMotionFrameMessage()) {
        self->frame_scheduler_.Consume(hwnd, wParam);
        return 0;
    }
    if (self->animating_out_ && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) return 0;
    const int depth = self->SubmenuDepth(hwnd);
    const bool is_sub = depth >= 0;
    if (is_sub && depth >= self->open_flyouts_ &&
        (msg == WM_MOUSEMOVE || msg == WM_MOUSELEAVE || msg == WM_MOUSEWHEEL ||
         msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP)) return 0;
    switch (msg) {
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &pt);
        RECT client{};
        GetClientRect(hwnd, &client);
        InflateRect(&client, -kShadowMargin, -kShadowMargin);
        return PtInRect(&client, pt) ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE)
            self->DismissForDeactivation(reinterpret_cast<HWND>(lParam));
        break;
    case WM_ACTIVATEAPP:
        if (!wParam) self->DismissForDeactivation(nullptr);
        break;
    case WM_CANCELMODE:
        self->DismissForDeactivation(nullptr);
        return 0;
    case WM_MOUSEWHEEL:
        self->aim_ = {};
        self->sub_pending_row_ = -1;
        if (is_sub) {
            auto& flyout = *self->flyouts_[depth];
            flyout.scroll_motion.ScrollBy(flyout.scroll_y,
                -GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA) *
                flyout.model.RowHeightPx() * 3.0f,
                std::max(0.0f, flyout.model.HeightPx() - flyout.body_height), flyout.body_height,
                AnimationTimeMs(), self->AnimationsEnabled());
            flyout.hover = -1;
            self->HideSubWindow(depth + 1);
            self->UpdateTooltip(-1);
            if (self->RenderSub(depth)) self->PresentSub(self->present_alpha_, depth);
            return 0;
        }
        if (self->max_visible_rows_ > 0) {
            self->scroll_motion_.ScrollBy(self->scroll_y_,
                -GET_WHEEL_DELTA_WPARAM(wParam) / static_cast<float>(WHEEL_DELTA) *
                self->model_.RowHeightPx() * 3.0f,
                std::max(0.0f, self->model_.HeightPx() - self->BodyHeightPx()), self->BodyHeightPx(),
                AnimationTimeMs(), self->AnimationsEnabled());
            self->hover_row_ = -1;
            self->HideSubWindow();
            self->UpdateTooltip(-1);
            if (self->Render()) self->PresentCurrent();
            return 0;
        }
        break;
    case WM_MOUSEMOVE: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (is_sub) self->OnSubMouse(pt, false, depth);
        else self->OnMouse(pt, false);
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (self->aim_.depth == depth + 1) self->aim_ = {};
        if (is_sub) {
            self->UpdateTooltip(-1);
            auto& flyout = *self->flyouts_[depth];
            if (flyout.hover != -1) {
                flyout.hover = -1;
                flyout.hover_swatch = -1;
                if (self->RenderSub(depth)) self->PresentSub(self->present_alpha_, depth);
            }
            if (self->sub_pending_depth_ == depth + 1) self->sub_pending_row_ = -1;
        } else {
            // Keep the flyout: the pointer may be crossing onto it.
            self->UpdateHover(-1);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        self->aim_ = {};
        self->StopScroll();
        if (!is_sub) {
            SetFocus(self->external_edit_ ? self->external_edit_ : self->edit_ ? self->edit_ : hwnd);
            self->BeginSliderDrag({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        }
        return 0; // press visual is skipped; invoke happens on release
    }
    case WM_CAPTURECHANGED:
        if (!is_sub) self->slider_drag_row_ = -1;
        break;
    case WM_RBUTTONUP:
        if (!is_sub) self->OnMouse({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)}, true, true);
        return 0;
    case WM_LBUTTONUP: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        if (is_sub) self->OnSubMouse(pt, true, depth);
        else self->OnMouse(pt, true);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        if (self->external_edit_) return MA_NOACTIVATE;
        if (self->filter_fn_) {
            SetFocus(self->edit_ ? self->edit_ : hwnd);
            return MA_ACTIVATE;
        }
        break;
    case WM_CTLCOLOREDIT: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, ChildEditTextColor(self->dark_));
        SetBkColor(hdc, ChildEditBackColor(self->dark_));
        if (!self->edit_brush_) {
            self->edit_brush_ = CreateSolidBrush(self->dark_ ? RGB(30, 30, 30) : RGB(255, 255, 255));
        }
        return reinterpret_cast<LRESULT>(ChildEditBackBrush(self->edit_brush_));
    }
    case WM_COMMAND:
        if (HIWORD(wParam) == EN_CHANGE && self->edit_ &&
            reinterpret_cast<HWND>(lParam) == self->edit_) {
            self->SyncFilterFromEdit();
            return 0;
        }
        break;
    case WM_CHAR:
        if (self->HandleFilterKey(msg, wParam)) return 0;
        break;
    case WM_GETDLGCODE:
        if (self->filter_fn_) return DLGC_WANTCHARS | DLGC_WANTARROWS | DLGC_WANTALLKEYS;
        break;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (!is_sub && self->path_icon_) {
            PAINTSTRUCT paint{};
            BeginPaint(hwnd, &paint);
            if (self->open_ && !self->animating_out_ && self->Render()) self->PresentCurrent();
            EndPaint(hwnd, &paint);
            return 0;
        }
        break;
    case WM_APP:
        if (self->open_ && !self->animating_out_) self->RefreshFilter();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

float FluentMenu::BodyHeightPx() const {
    if (max_visible_rows_ <= 0) return static_cast<float>(model_.HeightPx());
    return std::min(body_limit_px_ > 0 ? body_limit_px_ : static_cast<float>(model_.HeightPx()),
        model_.RowTopPx(std::min(max_visible_rows_, model_.Count())) + 4.0f * scale_);
}

void FluentMenu::LayoutWindow(POINT screen_pt, bool place_window) {
    if (place_window) StopScroll();
    int w = model_.WidthPx() + kShadowMargin * 2;
    int h = static_cast<int>(std::ceil(BodyHeightPx())) + (int)FilterHeaderPx() + kShadowMargin * 2;

    HMONITOR mon = MonitorFromPoint(screen_pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const bool context = !dropdown_ && !anchor_to_rect_ && !top_center_ && !filter_fn_;
    // Transparent shadow margins may extend beyond the work area.
    const int margin = context ? 0 : kShadowMargin;
    const float available = static_cast<float>(mi.rcWork.bottom - mi.rcWork.top - margin * 2) - FilterHeaderPx();
    if (max_visible_rows_ > 0 || model_.HeightPx() > available) {
        if (max_visible_rows_ <= 0) max_visible_rows_ = model_.Count();
        body_limit_px_ = std::max(model_.RowHeightPx(), available);
        h = static_cast<int>(std::ceil(BodyHeightPx())) + static_cast<int>(FilterHeaderPx()) + kShadowMargin * 2;
    }
    int x = screen_pt.x;
    int y = screen_pt.y;
    if (dropdown_) {
        const int gap = static_cast<int>(std::lround(4 * scale_));
        x = dropdown_rect_.left - kShadowMargin;
        y = dropdown_rect_.bottom + gap - kShadowMargin;
        // Keep the opening side stable while the optional slider changes height.
        float expanded_height = static_cast<float>(h);
        for (int i = 0; i < model_.Count(); ++i)
            if (model_.At(i)->choice_slider)
                expanded_height += kChoiceSliderHeightDip * scale_ - model_.RowHeightPx(i);
        if (y + expanded_height > mi.rcWork.bottom)
            y = dropdown_rect_.top - gap + kShadowMargin - h;
        x = std::max<int>(mi.rcWork.left, std::min<int>(x, mi.rcWork.right - w));
        y = std::max<int>(mi.rcWork.top, std::min<int>(y, mi.rcWork.bottom - h));
    } else if (anchor_to_rect_) {
        x = anchor_rect_.left - kShadowMargin;
        y = (external_edit_ ? anchor_rect_.bottom + static_cast<int>(4 * scale_) : anchor_rect_.top) - kShadowMargin;
        if (x + w > mi.rcWork.right) x = (std::max)(mi.rcWork.left, mi.rcWork.right - w);
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y + h > mi.rcWork.bottom) y = std::max(mi.rcWork.top, mi.rcWork.bottom - h);
    } else if (top_center_ && owner_) {
        RECT wr{};
        GetWindowRect(owner_, &wr);
        x = wr.left + ((wr.right - wr.left) - w) / 2;
        POINT top{ 0, static_cast<LONG>(std::lround(44.0f * scale_ + 4.0f * scale_)) };
        ClientToScreen(owner_, &top);
        y = top.y - kShadowMargin;
        if (x + w > mi.rcWork.right) x = (std::max)(mi.rcWork.left, mi.rcWork.right - w);
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        if (y + h > mi.rcWork.bottom) y = (std::max)(mi.rcWork.top, mi.rcWork.bottom - h);
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    } else {
        if (x + w > mi.rcWork.right) x = (std::max)(mi.rcWork.left, mi.rcWork.right - w);
        if (x < mi.rcWork.left) x = mi.rcWork.left;
        const int inset = context ? kShadowMargin : 0;
        y = std::max<int>(mi.rcWork.top - inset, std::min<int>(y, mi.rcWork.bottom - h + inset));
    }
    base_x_ = x;
    base_y_ = y;
    scroll_y_ = std::clamp(scroll_y_, 0.0f, std::max(0.0f, model_.HeightPx() - BodyHeightPx()));
    if (!place_window) return;
    LONG_PTR ex = GetWindowLongPtrW(hwnd_, GWL_EXSTYLE);
    if (filter_fn_ && !external_edit_)
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex & ~WS_EX_NOACTIVATE);
    else
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, ex | WS_EX_NOACTIVATE);
    SetWindowPos(hwnd_, topmost_ ? HWND_TOPMOST : HWND_TOP, x, y, w, h,
                 (filter_fn_ && !external_edit_) ? SWP_SHOWWINDOW : (SWP_NOACTIVATE | SWP_SHOWWINDOW));
}

bool FluentMenu::Render() {
    // While the flyout is open its header row stays visually active even if
    // the pointer moved into the flyout window.
    const int hov = hover_row_ >= 0 ? hover_row_ :
        open_flyouts_ > 0 ? flyouts_[0]->parent_row : -1;
    return RenderSurface(model_, hov, hover_swatch_, FilterHeaderPx(),
                         filter_fn_ != nullptr, surf_);
}

bool FluentMenu::RenderSub(int depth) {
    if (depth < 0 || depth >= open_flyouts_) return false;
    auto& flyout = *flyouts_[depth];
    const int hover = flyout.hover >= 0 ? flyout.hover :
        depth + 1 < open_flyouts_ ? flyouts_[depth + 1]->parent_row : -1;
    return RenderSurface(flyout.model, hover, flyout.hover_swatch, 0.0f, false, flyout.surface);
}

bool FluentMenu::RenderSurface(const FluentMenuModel& model, int hover_row, int hover_swatch,
                               float header_px, bool draw_filter_field, Surface& s) {
    ID2D1DeviceContext* dc = compositor_ ? compositor_->Dc() : nullptr;
    if (!dc || model.Count() == 0) return false;

    const int cw = model.WidthPx();
    const int header = (int)header_px;
    const bool main = &model == &model_;
    Flyout* flyout = nullptr;
    if (!main) {
        for (const auto& candidate : flyouts_)
            if (&candidate->model == &model) { flyout = candidate.get(); break; }
        if (!flyout) return false;
    }
    const int body = static_cast<int>(std::ceil(main ? BodyHeightPx() : flyout->body_height));
    const int ch = body + header;
    const int w = cw + kShadowMargin * 2;
    const int h = ch + kShadowMargin * 2;

    D2D1_SIZE_U size{ (UINT32)w, (UINT32)h };
    auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> bmp;
    if (FAILED(dc->CreateBitmap(size, nullptr, 0, props, &bmp))) return false;

    ComPtr<ID2D1Image> old_target;
    dc->GetTarget(&old_target);
    dc->SetTarget(bmp.get());
    // Match the main compositor: grayscale text AA. Default ClearType writes
    // subpixel RGB coverage that survives premultiplied readback as ghosted
    // glyphs (worst on CJK) once composited by UpdateLayeredWindow.
    const D2D1_TEXT_ANTIALIAS_MODE old_text_aa = dc->GetTextAntialiasMode();
    dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dc->BeginDraw();
    dc->Clear(D2D1::ColorF(0, 0, 0, 0));

    const auto card = D2D1::RectF((float)kShadowMargin, (float)kShadowMargin,
                                  (float)(kShadowMargin + cw), (float)(kShadowMargin + ch));
    const auto drop = (anchor_to_rect_ && header > 0)
        ? D2D1::RectF(card.left, card.top + (float)header, card.right, card.bottom)
        : card;
    Theme theme = IsHighContrast() ? MakeHighContrastTheme() : MakeTheme(dark_, accent_);
    const float radius = theme.radius_flyout * scale_;

    // Drop shadow: card silhouette -> CLSID_D2D1Shadow, drawn with an offset.
    ComPtr<ID2D1CommandList> card_list;
    if (drop.right > drop.left && drop.bottom > drop.top &&
        SUCCEEDED(dc->CreateCommandList(&card_list))) {
        dc->SetTarget(card_list.get());
        ComPtr<ID2D1SolidColorBrush> black;
        dc->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1.0f), &black);
        dc->FillRoundedRectangle(D2D1::RoundedRect(drop, radius, radius), black.get());
        card_list->Close();
        dc->SetTarget(bmp.get());

        ComPtr<ID2D1Effect> shadow;
        if (SUCCEEDED(dc->CreateEffect(kShadowEffectClsid, &shadow))) {
            shadow->SetInput(0, card_list.get());
            shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, 7.0f);
            shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0.0f, 0.0f, 0.0f, 0.36f));
            dc->DrawImage(shadow.get(), D2D1::Point2F(0.0f, 4.0f * scale_));
        }
    }

    const POINT origin = main ? POINT{base_x_, base_y_} : POINT{flyout->x, flyout->y};
    MenuBackdropSource& backdrop_source = main ? backdrop_source_ : flyout->backdrop_source;
    const HWND popup = main ? hwnd_ : flyout->hwnd;
    const bool allow_capture = popup && !IsWindowVisible(popup);
    const bool acrylic = !snapshot_ && s.backdrop.Draw(*compositor_, backdrop_source, drop,
        origin, dark_, scale_, allow_capture);
    const bool high_contrast = IsHighContrast();
    if (painter_.BeginFrame(theme, high_contrast)) {
        if (drop.right > drop.left && drop.bottom > drop.top)
            painter_.DrawMenuSurface(drop, acrylic);
        if (anchor_to_rect_ && header > 0) {
            fluent::ControlState bar;
            bar.focused = true;
            painter_.DrawTextFieldFrame(
                D2D1::RectF(card.left, card.top, card.right, card.top + (float)header), bar);
        }
        float y = (float)kShadowMargin;
        if (header > 0 && draw_filter_field && !anchor_to_rect_) {
            fluent::TextFieldSpec field;
            field.bounds = D2D1::RectF(card.left + 8.0f * scale_, card.top + 6.0f * scale_,
                                       card.right - 8.0f * scale_, card.top + (float)header - 4.0f * scale_);
            field.placeholder = filter_placeholder_.empty()
                ? pulse::l10n::Get(pulse::l10n::StringId::TabMenuSearch) : filter_placeholder_;
            field.text = filter_query_;
            field.leading_glyph = L"\xE721";
            field.state.focused = true;
            field.suppress_text = edit_ != nullptr;
            painter_.DrawTextField(field);
        }
        if (header > 0) y += (float)header;
        const float viewport_top = y, viewport_bottom = y + body;
        dc->PushAxisAlignedClip(D2D1::RectF(static_cast<float>(kShadowMargin), y,
            static_cast<float>(kShadowMargin + cw), y + body), D2D1_ANTIALIAS_MODE_ALIASED);
        y += model.RowTopPx(0) - (main ? scroll_y_ : flyout->scroll_y);
        for (int i = 0; i < model.Count(); ++i) {
            const FluentMenuItem* it = model.At(i);
            if (y >= viewport_bottom) break;
            const float height = model.RowHeightPx(i);
            const float next_y = y + height +
                (it->separator_after ? fluent::kMenuSeparatorHeight * scale_ : 0.0f);
            if (next_y <= viewport_top) { y = next_y; continue; }
            fluent::MenuItemSpec spec;
            spec.bounds = D2D1::RectF((float)kShadowMargin, y,
                                      (float)(kShadowMargin + cw), y + height);
            if (!it->choices.empty()) {
                if (height > 0.0f) {
                    auto full = spec.bounds;
                    const float slider_height = kChoiceSliderHeightDip * scale_;
                    const bool revealing = it->choice_slider && height < slider_height;
                    if (revealing) {
                        full.bottom = full.top + slider_height;
                        dc->PushLayer(D2D1::LayerParameters(spec.bounds, nullptr,
                            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), height / slider_height), nullptr);
                    }
                    DrawChoices(painter_, *compositor_, theme, *it, full,
                        i == hover_row && it->enabled ? (hover_swatch >= 0 ? hover_swatch : it->selected_choice) : -1,
                        scale_, high_contrast);
                    if (revealing) dc->PopLayer();
                }
                if (it->separator_after) {
                    spec.separator_after = true;
                    painter_.DrawMenuItem(spec);
                }
                y = next_y;
                continue;
            }
            spec.text = it->text;
            spec.glyph = it->glyph;
            spec.glyph_scale = it->glyph_scale;
            spec.shortcut = it->shortcut;
            spec.shortcut_inline = it->shortcut_inline;
            spec.inline_label_width = model.InlineLabelWidthPx();
            spec.badge_text = it->badge_text;
            spec.has_submenu = !it->children.empty();
            spec.state.enabled = it->enabled;
            // A quick-swatch strip owns its hover feedback per dot; treating it
            // as a regular menu row produces a misleading full-width highlight.
            spec.state.hovered = (i == hover_row && it->quick_swatches.empty());
            spec.separator_after = it->separator_after;
            spec.has_swatch = it->has_swatch;
            spec.checked = it->checked;
            spec.toggle = it->toggle;
            spec.secondary = it->secondary;
            spec.mixed = it->mixed;
            spec.radio = it->radio;
            spec.radio_group = it->radio_group;
            spec.active_choice = it->active_choice;
            spec.pictogram = it->pictogram;
            spec.swatch_color = it->swatch_color;
            if (it->trailing_command) spec.bounds.right -= 32.0f * scale_;
            ID2D1Bitmap* path_icon = !high_contrast && path_icon_ && !it->icon_path.empty()
                ? path_icon_(hwnd_, it->icon_path, 16.0f * scale_) : nullptr;
            if (path_icon) spec.glyph = {};
            painter_.DrawMenuItem(spec);
            if (path_icon) {
                const float left = spec.bounds.left + 16.0f * scale_;
                const auto icon_bounds = toolbar_icons::CenteredIconRect(
                    {left, spec.bounds.top, left + 20.0f * scale_, spec.bounds.bottom}, 16.0f * scale_);
                dc->DrawBitmap(path_icon, &icon_bounds, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,
                    nullptr, nullptr);
            }
            if (it->trailing_command && i == hover_row && it->enabled) {
                const float right = static_cast<float>(kShadowMargin + cw) - 8.0f * scale_;
                painter_.DrawGlyph(L"\xE711", D2D1::RectF(right - 20.0f * scale_,
                    y + 8.0f * scale_, right, y + 28.0f * scale_), theme.text_secondary);
            }
            if (!it->quick_swatches.empty()) {
                const float spacing = SwatchSpacingDip(*it) * scale_;
                const float strip_width = spacing * static_cast<float>(it->quick_swatches.size() - 1);
                const float first = static_cast<float>(kShadowMargin) +
                    (static_cast<float>(cw) - strip_width) * 0.5f;
                const float center_y = (spec.bounds.top + spec.bounds.bottom) * 0.5f;
                for (size_t swatch_index = 0; swatch_index < it->quick_swatches.size(); ++swatch_index) {
                    const auto& swatch = it->quick_swatches[swatch_index];
                    const float center_x = first + spacing * static_cast<float>(swatch_index);
                    const bool hovered = i == hover_row &&
                                         static_cast<int>(swatch_index) == hover_swatch;
                    if (!swatch.glyph.empty()) {
                        // Icon button with its own hover surface.
                        const float half_w = 18.0f * scale_;
                        const float half_h = 13.0f * scale_;
                        const D2D1_RECT_F pill = D2D1::RectF(
                            center_x - half_w, center_y - half_h,
                            center_x + half_w, center_y + half_h);
                        if (hovered && it->enabled)
                            painter_.FillRoundedRect(pill, 4.0f * scale_, high_contrast ? theme.fill_selected : theme.fill_hover);
                        const float g = 8.0f * scale_;
                        painter_.DrawGlyph(swatch.glyph,
                            D2D1::RectF(center_x - g, center_y - g, center_x + g, center_y + g),
                            it->enabled ? (high_contrast && hovered ? theme.text_selected : theme.text) : theme.text_disabled,
                            !it->enabled);
                    } else {
                        painter_.DrawTagDotState(D2D1::Point2F(center_x, center_y), 6.0f,
                                                 swatch.color, swatch.checked, swatch.mixed,
                                                 hovered);
                    }
                }
            }
            y = next_y;
        }
        dc->PopAxisAlignedClip();
    }

    HRESULT hr = dc->EndDraw();
    dc->SetTextAntialiasMode(old_text_aa);
    dc->SetTarget(old_target.get());
    if (FAILED(hr)) return false;

    // GPU -> CPU readback.
    auto cpu_props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f, 96.0f);
    ComPtr<ID2D1Bitmap1> cpu;
    if (FAILED(dc->CreateBitmap(size, nullptr, 0, cpu_props, &cpu))) return false;
    if (FAILED(cpu->CopyFromBitmap(nullptr, bmp.get(), nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;

    // (Re)create the staging DIB.
    if (!s.mem_dc) s.mem_dc = CreateCompatibleDC(nullptr);
    if (s.dib && (s.w != w || s.h != h)) {
        DeleteObject(s.dib);
        s.dib = nullptr;
    }
    if (!s.dib) {
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        s.dib = CreateDIBSection(s.mem_dc, &bmi, DIB_RGB_COLORS, &s.bits, nullptr, 0);
        if (!s.dib) {
            cpu->Unmap();
            return false;
        }
        s.w = w;
        s.h = h;
    }
    for (int row = 0; row < h; ++row) {
        std::memcpy(static_cast<uint8_t*>(s.bits) + (size_t)row * w * 4,
                    static_cast<const uint8_t*>(mapped.bits) + (size_t)row * mapped.pitch,
                    (size_t)w * 4);
    }
    cpu->Unmap();
    return true;
}

void FluentMenu::Present(BYTE alpha, int y_offset_px) {
    if (!surf_.dib || !surf_.bits) return;
    HGDIOBJ old = SelectObject(surf_.mem_dc, surf_.dib);
    POINT dst{ base_x_, base_y_ + y_offset_px };
    POINT src{ 0, 0 };
    SIZE sz{ surf_.w, surf_.h };
    BLENDFUNCTION blend{ AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA };
    ++present_count_;
    UpdateLayeredWindow(hwnd_, nullptr, &dst, &sz, surf_.mem_dc, &src, 0, &blend, ULW_ALPHA);
    SelectObject(surf_.mem_dc, old);
    present_offset_ = y_offset_px;
    present_alpha_ = alpha;
    for (int depth = 0; depth < open_flyouts_; ++depth) {
        PositionSubmenu(true, depth);
        PresentSub(alpha, depth);
    }
    if (filter_fn_ && edit_ && open_)
        PlaceFilterEdit(y_offset_px);
}

void FluentMenu::PresentCurrent() {
    Present(present_alpha_, present_offset_);
}

FluentMenu::Flyout::~Flyout() {
    if (hwnd) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        DestroyWindow(hwnd);
    }
    if (surface.dib) DeleteObject(surface.dib);
    if (surface.mem_dc) DeleteDC(surface.mem_dc);
}

int FluentMenu::SubmenuDepth(HWND window) const {
    if (!window) return -1;
    for (int depth = 0; depth < static_cast<int>(flyouts_.size()); ++depth)
        if (flyouts_[depth]->hwnd == window) return depth;
    return -1;
}

void FluentMenu::PresentSub(BYTE alpha, int depth) {
    if (depth < 0 || depth >= open_flyouts_) return;
    auto& flyout = *flyouts_[depth];
    auto& surface = flyout.surface;
    if (!flyout.hwnd || !surface.dib || !surface.bits) return;
    HGDIOBJ old = SelectObject(surface.mem_dc, surface.dib);
    POINT dst{flyout.x, flyout.y};
    POINT src{0, 0};
    SIZE sz{surface.w, surface.h};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    ++present_count_;
    UpdateLayeredWindow(flyout.hwnd, nullptr, &dst, &sz, surface.mem_dc, &src, 0,
                        &blend, ULW_ALPHA);
    SelectObject(surface.mem_dc, old);
}

bool FluentMenu::EnsureSubWindow(int depth) {
    if (!hwnd_ || depth < 0 || depth > static_cast<int>(flyouts_.size())) return false;
    if (depth == static_cast<int>(flyouts_.size())) flyouts_.push_back(std::make_unique<Flyout>());
    auto& flyout = *flyouts_[depth];
    if (flyout.hwnd) return true;
    flyout.hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kMenuClass, L"PulseSubMenu", WS_POPUP, 0, 0, 10, 10, hwnd_, nullptr,
        GetModuleHandleW(nullptr), this);
    return flyout.hwnd != nullptr;
}

void FluentMenu::HideSubWindow(int depth) {
    if (aim_.depth >= depth) aim_ = {};
    if (sub_pending_depth_ >= depth) sub_pending_row_ = -1;
    for (int i = open_flyouts_ - 1; i >= depth; --i) {
        auto& flyout = *flyouts_[i];
        flyout.scroll_motion.Reset();
        ShowWindow(flyout.hwnd, SW_HIDE);
        flyout.parent_row = -1;
        flyout.parent_text.clear();
        flyout.hover = -1;
        flyout.hover_swatch = -1;
        flyout.backdrop_source.Reset();
        flyout.surface.backdrop.Reset();
    }
    open_flyouts_ = std::min(open_flyouts_, depth);
}

void FluentMenu::OpenSubmenu(int row, int depth) {
    if (depth < 0 || depth > open_flyouts_) return;
    const auto& parent = depth == 0 ? model_ : flyouts_[depth - 1]->model;
    const auto* item = parent.At(row);
    if (!item || !item->enabled || item->children.empty() || !compositor_) return;
    if (depth < open_flyouts_ && flyouts_[depth]->parent_row == row) return;
    StopScroll();
    if (!EnsureSubWindow(depth)) return;
    const auto previous = aim_;
    HideSubWindow(depth);
    if (previous.depth == depth && previous.row == row && !previous.deadline) aim_ = previous;
    if (depth == 0) {
        hover_row_ = row;
        hover_swatch_ = -1;
    } else {
        flyouts_[depth - 1]->hover = row;
        flyouts_[depth - 1]->hover_swatch = -1;
    }
    auto& flyout = *flyouts_[depth];
    flyout.model.SetItems(item->children);
    flyout.model.Layout(compositor_->DwriteFactory(), scale_, 0, compositor_);
    flyout.parent_row = row;
    flyout.parent_text = item->text;
    flyout.scroll_y = 0.0f;
    flyout.scroll_motion.Reset();
    open_flyouts_ = depth + 1;
    PositionSubmenu(false, depth);
    if (!RenderSub(depth)) {
        HideSubWindow(depth);
    } else {
        PresentSub(present_alpha_, depth);
        PositionSubmenu(true, depth);
    }
    if (depth > 0 && RenderSub(depth - 1)) PresentSub(present_alpha_, depth - 1);
    if (Render()) PresentCurrent();
}

void FluentMenu::PositionSubmenu(bool show, int depth) {
    if (depth < 0 || depth >= open_flyouts_) return;
    auto& flyout = *flyouts_[depth];
    const auto& parent = depth == 0 ? model_ : flyouts_[depth - 1]->model;
    const int parent_x = depth == 0 ? base_x_ : flyouts_[depth - 1]->x;
    const int parent_y = depth == 0 ? base_y_ + present_offset_ : flyouts_[depth - 1]->y;
    const float parent_scroll = depth == 0 ? scroll_y_ : flyouts_[depth - 1]->scroll_y;
    const float header = depth == 0 ? FilterHeaderPx() : 0.0f;
    const int content_w = flyout.model.WidthPx();
    const int overlap = static_cast<int>(std::lround(4.0f * scale_));
    MONITORINFO mi{sizeof(mi)};
    const POINT anchor{parent_x + kShadowMargin, parent_y + kShadowMargin};
    GetMonitorInfoW(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST), &mi);
    flyout.body_height = std::min(static_cast<float>(flyout.model.HeightPx()),
        static_cast<float>(std::max(1L, mi.rcWork.bottom - mi.rcWork.top)));
    flyout.scroll_y = std::clamp(flyout.scroll_y, 0.0f,
        std::max(0.0f, flyout.model.HeightPx() - flyout.body_height));
    const int w = content_w + kShadowMargin * 2;
    const int h = static_cast<int>(std::ceil(flyout.body_height)) + kShadowMargin * 2;
    int y = parent_y + static_cast<int>(header + parent.RowTopPx(flyout.parent_row) - parent_scroll) -
        static_cast<int>(flyout.model.RowTopPx(0));
    int x = parent_x + parent.WidthPx() - overlap;
    // Continue the current cascade direction when possible, then clamp the card.
    const bool parent_opened_left = depth > 0 && parent_x < (depth == 1 ? base_x_ : flyouts_[depth - 2]->x);
    if (parent_opened_left || x + kShadowMargin + content_w > mi.rcWork.right)
        x = parent_x - content_w + overlap;
    x = std::clamp(x, static_cast<int>(mi.rcWork.left) - kShadowMargin,
        std::max(static_cast<int>(mi.rcWork.left) - kShadowMargin, static_cast<int>(mi.rcWork.right) - content_w - kShadowMargin));
    y = std::clamp(y, static_cast<int>(mi.rcWork.top) - kShadowMargin,
        std::max(static_cast<int>(mi.rcWork.top) - kShadowMargin, static_cast<int>(mi.rcWork.bottom) - h + kShadowMargin));
    flyout.x = x;
    flyout.y = y;
    SetWindowPos(flyout.hwnd, topmost_ ? HWND_TOPMOST : HWND_TOP, x, y, w, h,
        SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : SWP_NOZORDER));
}

void FluentMenu::CloseSubmenu(int depth) {
    const bool was_open = depth < open_flyouts_;
    HideSubWindow(depth);
    UpdateTooltip(-1);
    if (was_open && open_ && !animating_out_) {
        if (depth > 0 && RenderSub(depth - 1)) PresentSub(present_alpha_, depth - 1);
        if (Render()) PresentCurrent();
    }
}

void FluentMenu::ScheduleSubmenu(int row, int depth) {
    const auto& parent = depth == 0 ? model_ : flyouts_[depth - 1]->model;
    const auto* item = parent.At(row);
    if (item && item->enabled && !item->children.empty()) {
        if (depth < open_flyouts_ && flyouts_[depth]->parent_row == row) {
            sub_pending_row_ = -1;
            return;
        }
        if ((depth >= open_flyouts_ || flyouts_[depth]->parent_row != row) &&
            (sub_pending_row_ != row || sub_pending_depth_ != depth)) {
            sub_pending_row_ = row;
            sub_pending_depth_ = depth;
            sub_pending_since_ = std::chrono::steady_clock::now();
        }
    } else {
        sub_pending_row_ = -1;
        if (row >= 0 && depth < open_flyouts_) CloseSubmenu(depth);
    }
}

// Track the last point on the open header in parent client coordinates.
// Only the currently traversed level can own a deferred hover.
bool FluentMenu::DeferHover(int depth, int row, POINT point) {
    if (depth < open_flyouts_ && aim_.depth == depth) {
        const auto& child = *flyouts_[depth];
        if (aim_.row == child.parent_row && row != child.parent_row) {
            const int parent_x = depth ? flyouts_[depth - 1]->x : base_x_;
            const int parent_y = depth ? flyouts_[depth - 1]->y : base_y_ + present_offset_;
            const bool left = child.x < parent_x;
            const int edge = child.x - parent_x + kShadowMargin + (left ? child.model.WidthPx() : 0);
            const float span = static_cast<float>(edge - aim_.anchor.x);
            const bool forward = left ? point.x <= aim_.last.x : point.x >= aim_.last.x;
            const auto now = AnimationTimeMs();
            if (forward && (left ? span < 0 : span > 0) && (!aim_.deadline || now < aim_.deadline)) {
                const float t = static_cast<float>(point.x - aim_.anchor.x) / span;
                const float top = static_cast<float>(child.y - parent_y + kShadowMargin - aim_.anchor.y);
                const float tolerance = 6.0f * scale_;
                const float dy = static_cast<float>(point.y - aim_.anchor.y);
                if (t > 0 && t <= 1 && dy >= t * (top - tolerance) &&
                    dy <= t * (top + child.body_height + tolerance)) {
                    if (!aim_.deadline) aim_.deadline = now + 300;
                    aim_.last = point;
                    return true;
                }
            }
        }
    }
    aim_ = {depth, row, point, point};
    return false;
}

void FluentMenu::ExpireHover(uint64_t now) {
    if (!aim_.deadline || now < aim_.deadline) return;
    const auto expired = aim_;
    aim_ = {};
    if (expired.depth) OnSubMouse(expired.last, false, expired.depth - 1);
    else OnMouse(expired.last, false);
    // The triangle timeout already covers the normal hover dwell.
    if (sub_pending_row_ >= 0 && sub_pending_depth_ == expired.depth)
        OpenSubmenu(sub_pending_row_, expired.depth);
}

void FluentMenu::OnSubMouse(POINT client_pt, bool button_up, int depth) {
    if (!open_ || animating_out_ || depth < 0 || depth >= open_flyouts_) return;
    auto& flyout = *flyouts_[depth];
    const float y = static_cast<float>(client_pt.y - kShadowMargin);
    int row = client_pt.x >= kShadowMargin && client_pt.x < kShadowMargin + flyout.model.WidthPx() &&
        y >= 0 && y < flyout.body_height ? flyout.model.HitTestRow(y + flyout.scroll_y) : -1;
    const auto* item = flyout.model.At(row);
    if (item && !item->enabled) row = -1;
    if (!button_up && DeferHover(depth + 1, row, client_pt)) return;
    if (button_up) {
        if (row < 0) return;
        aim_ = {};
        if (item && item->enabled && !item->children.empty()) {
            aim_ = {depth + 1, row, client_pt, client_pt};
            OpenSubmenu(row, depth + 1);
        } else {
            const int command = InvokeAt(flyout.model, row, static_cast<float>(client_pt.x));
            if (command != 0) InvokeCommand(command);
        }
        return;
    }
    const int swatch = HitTestSwatch(flyout.model, row, static_cast<float>(client_pt.x));
    if (row != flyout.hover || swatch != flyout.hover_swatch) {
        flyout.hover = row;
        flyout.hover_swatch = swatch;
        if (RenderSub(depth)) PresentSub(present_alpha_, depth);
    }
    UpdateTooltip(row, depth);
    ScheduleSubmenu(row, depth + 1);
}

void FluentMenu::BeginSliderDrag(POINT client_pt) {
    if (!open_ || animating_out_) return;
    const float y = static_cast<float>(client_pt.y - kShadowMargin) - FilterHeaderPx();
    if (client_pt.x < kShadowMargin || client_pt.x >= kShadowMargin + model_.WidthPx() ||
        y < 0 || y >= BodyHeightPx()) return;
    const int row = model_.HitTestRow(y + scroll_y_);
    const auto* item = model_.At(row);
    if (!item || !item->enabled || !item->choice_slider) return;
    slider_drag_row_ = row;
    SetCapture(hwnd_);
    OnMouse(client_pt, false);
}

void FluentMenu::OnMouse(POINT client_pt, bool button_up, bool context) {
    if (context && slider_drag_row_ >= 0) return;
    if (!open_ || animating_out_) return;
    if (slider_drag_row_ >= 0) {
        const int row = slider_drag_row_;
        const auto* item = model_.At(row);
        const int choice = HitTestSwatch(row, static_cast<float>(client_pt.x));
        if (button_up) {
            slider_drag_row_ = -1;
            if (GetCapture() == hwnd_) ReleaseCapture();
        }
        UpdateHover(row, choice);
        if (item && choice >= 0 && choice != item->selected_choice)
            InvokeCommand(item->choices[choice].command);
        UpdateTooltip(row);
        return;
    }
    float y = (float)client_pt.y - (float)kShadowMargin - FilterHeaderPx();
    int row = client_pt.x >= kShadowMargin && client_pt.x < kShadowMargin + model_.WidthPx() &&
        y >= 0 && y < BodyHeightPx() ? model_.HitTestRow(y + scroll_y_) : -1;
    const FluentMenuItem* it = model_.At(row);
    if (context) {
        if (it && it->enabled && it->context_command) InvokeCommand(it->context_command);
        return;
    }
    const bool flyout_header = it && it->enabled && !it->children.empty();
    if (!button_up && DeferHover(0, row, client_pt)) return;
    if (button_up) {
        if (row < 0) return;
        aim_ = {};
        if (flyout_header) {
            aim_ = {0, row, client_pt, client_pt};
            OpenSubmenu(row); // a header never returns a command
            return;
        }
        if (const int cmd = InvokeAt(row, static_cast<float>(client_pt.x))) InvokeCommand(cmd);
        return;
    }
    UpdateHover(row, HitTestSwatch(row, static_cast<float>(client_pt.x)));
    UpdateTooltip(row);
    ScheduleSubmenu(row, 0);
}

void FluentMenu::UpdateTooltip(int row, int depth) {
    const bool child = depth >= 0 && depth < open_flyouts_;
    const auto& model = child ? flyouts_[depth]->model : model_;
    const int choice = child ? flyouts_[depth]->hover_swatch : hover_swatch_;
    const auto* item = model.At(row);
    std::wstring text = model.TooltipText(row);
    if (item && choice >= 0) {
        if (choice < static_cast<int>(item->quick_swatches.size()) && !item->quick_swatches[choice].tooltip.empty())
            text = item->quick_swatches[choice].tooltip;
        else if (item->choice_slider && choice < static_cast<int>(item->choices.size()))
            text = item->choices[choice].text;
    }
    if (text == tooltip_text_) return;
    if (!tooltip_ && !text.empty() && hwnd_) {
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW,
            nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP, CW_USEDEFAULT,
            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, hwnd_, nullptr,
            GetModuleHandleW(nullptr), nullptr);
        if (tooltip_) {
            TOOLINFOW ti{sizeof(ti)};
            ti.uFlags = TTF_TRACK | TTF_ABSOLUTE;
            ti.hwnd = hwnd_;
            ti.uId = 1;
            ti.lpszText = const_cast<wchar_t*>(L"");
            SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&ti));
            SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(480 * scale_));
        }
    }
    tooltip_text_ = text;
    if (!tooltip_) return;
    TOOLINFOW ti{sizeof(ti)};
    ti.hwnd = hwnd_;
    ti.uId = 1;
    ti.lpszText = tooltip_text_.data();
    SendMessageW(tooltip_, TTM_TRACKACTIVATE, FALSE, reinterpret_cast<LPARAM>(&ti));
    SendMessageW(tooltip_, TTM_UPDATETIPTEXTW, 0, reinterpret_cast<LPARAM>(&ti));
    if (!text.empty()) {
        POINT pt{};
        GetCursorPos(&pt);
        SendMessageW(tooltip_, TTM_TRACKPOSITION, 0, MAKELPARAM(pt.x + 16, pt.y + 20));
        SendMessageW(tooltip_, TTM_TRACKACTIVATE, TRUE, reinterpret_cast<LPARAM>(&ti));
    }
}

void FluentMenu::UpdateHover(int row, int swatch) {
    if (row >= 0) {
        const FluentMenuItem* it = model_.At(row);
        if (it && !it->enabled) {
            row = -1;
            swatch = -1;
        } else if (!it || (it->quick_swatches.empty() && it->choices.empty())) {
            swatch = -1;
        }
    }
    if (row == hover_row_ && swatch == hover_swatch_) return;
    UpdateTooltip(-1);
    hover_row_ = row;
    hover_swatch_ = swatch;
    if (row >= 0 && max_visible_rows_ > 0 && !scroll_motion_.Pending()) {
        const float top = model_.RowTopPx(row);
        if (top < scroll_y_) scroll_y_ = top;
        if (top + model_.RowHeightPx(row) > scroll_y_ + BodyHeightPx())
            scroll_y_ = top + model_.RowHeightPx(row) - BodyHeightPx();
    }
    if (Render()) PresentCurrent();
}

int FluentMenu::HitTestSwatch(int row, float client_x) const {
    return HitTestSwatch(model_, row, client_x);
}

int FluentMenu::HitTestSwatch(const FluentMenuModel& model, int row, float client_x) const {
    const FluentMenuItem* item = model.At(row);
    if (!item || !item->enabled) return -1;
    if (!item->choices.empty()) {
        const D2D1_RECT_F bounds{static_cast<float>(kShadowMargin), 0,
            static_cast<float>(kShadowMargin + model.WidthPx()), 0};
        const int count = static_cast<int>(item->choices.size());
        if (item->choice_slider) {
            const float first = SliderStepX(bounds, 0, count, scale_);
            const float last = SliderStepX(bounds, count - 1, count, scale_);
            return static_cast<int>(std::lround(std::clamp((client_x - first) / (last - first), 0.0f, 1.0f) *
                (count - 1)));
        }
        for (int i = 0; i < count; ++i) {
            const auto tile = ChoiceTile(bounds, i, count, scale_);
            if (client_x >= tile.left && client_x < tile.right) return i;
        }
        return -1;
    }
    if (item->quick_swatches.empty()) return -1;
    const float spacing = SwatchSpacingDip(*item) * scale_;
    const float radius = SwatchHitRadiusDip(*item) * scale_;
    const float strip_width = spacing * static_cast<float>(item->quick_swatches.size() - 1);
    const float first = static_cast<float>(kShadowMargin) +
        (static_cast<float>(model.WidthPx()) - strip_width) * 0.5f;
    for (size_t i = 0; i < item->quick_swatches.size(); ++i) {
        const float center = first + spacing * static_cast<float>(i);
        if (std::abs(client_x - center) <= radius)
            return static_cast<int>(i);
    }
    return -1;
}

int FluentMenu::InvokeRow(int row) {
    const FluentMenuItem* it = model_.At(row);
    if (!it || !it->enabled) return 0;
    return it->command;
}

void FluentMenu::InvokeCommand(int command) {
    if (!open_ || animating_out_) return;
    if (command_fn_ && command_fn_(command)) return;
    result_ = command;
    BeginDismiss();
}

int FluentMenu::InvokeAt(int row, float client_x) const {
    return InvokeAt(model_, row, client_x);
}

int FluentMenu::InvokeAt(const FluentMenuModel& model, int row, float client_x) const {
    const FluentMenuItem* item = model.At(row);
    if (item && item->enabled && !item->choices.empty()) {
        const int choice = HitTestSwatch(model, row, client_x);
        return choice >= 0 ? item->choices[choice].command : 0;
    }
    if (item && item->enabled && item->trailing_command &&
        client_x >= kShadowMargin + model.WidthPx() - 36.0f * scale_ &&
        client_x < kShadowMargin + model.WidthPx() - 6.0f * scale_)
        return item->trailing_command;
    if (!item || !item->enabled || item->quick_swatches.empty())
        return item && item->enabled ? item->command : 0;
    const int swatch = HitTestSwatch(model, row, client_x);
    if (swatch >= 0) return item->quick_swatches[static_cast<size_t>(swatch)].command;
    return item->command;
}

float FluentMenu::FilterHeaderPx() const {
    if (!filter_fn_ || external_edit_) return 0.0f;
    if (anchor_to_rect_) {
        const float h = static_cast<float>(anchor_rect_.bottom - anchor_rect_.top);
        return (std::max)(h, 32.0f * scale_);
    }
    return 44.0f * scale_;
}

bool FluentMenu::IsPaletteHwnd(HWND hwnd) const {
    return hwnd && (hwnd == hwnd_ || hwnd == edit_ || hwnd == external_edit_ ||
        (SubmenuDepth(hwnd) >= 0 && SubmenuDepth(hwnd) < open_flyouts_));
}

bool FluentMenu::EnsureFilterEdit() {
    if (!filter_fn_ || !hwnd_ || external_edit_) return false;
    if (!edit_font_) {
        const int height = -std::max(14, static_cast<int>(std::lround(14.0f * scale_)));
        edit_font_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, typography::PreferredTextFamily());
        if (!edit_font_) {
            edit_font_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
        }
    }
    if (edit_brush_) { DeleteObject(edit_brush_); edit_brush_ = nullptr; }
    edit_brush_ = CreateSolidBrush(dark_ ? RGB(30, 30, 30) : RGB(255, 255, 255));
    if (edit_) {
        SendMessageW(edit_, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
        return true;
    }

    edit_ = CreateChildEdit(hwnd_);
    if (!edit_) return false;
    SetWindowTheme(edit_, L"", L"");
    if (!compositor_ || !compositor_->CustomEditEnabled())
        SetLayeredWindowAttributes(edit_, 0, 255, LWA_ALPHA);
    SendMessageW(edit_, WM_SETFONT, (WPARAM)edit_font_, TRUE);
    SendMessageW(edit_, EM_SETCUEBANNER, TRUE,
        reinterpret_cast<LPARAM>(l10n::Get(l10n::StringId::TabMenuSearch).c_str()));
    SetWindowSubclass(edit_, FilterEditProc, 1, reinterpret_cast<DWORD_PTR>(this));
    return true;
}

void FluentMenu::PlaceFilterEdit(int y_offset_px) {
    if (!edit_ || !filter_fn_ || external_edit_) return;
    const float s = scale_;
    int x = 0, y = 0, w = 40, cell_h = 18;
    if (anchor_to_rect_) {
        const float left = 12.0f * s;
        const float right = 8.0f * s;
        x = anchor_rect_.left + static_cast<int>(std::lround(left));
        w = std::max(40, static_cast<int>(std::lround(
            static_cast<float>(anchor_rect_.right - anchor_rect_.left) - left - right)));
        cell_h = std::max(18, static_cast<int>(anchor_rect_.bottom - anchor_rect_.top));
        y = anchor_rect_.top;
    } else {
        const float header = FilterHeaderPx();
        const float field_l = static_cast<float>(kShadowMargin) + 8.0f * s;
        const float field_t = static_cast<float>(kShadowMargin) + 6.0f * s;
        const float field_r = static_cast<float>(kShadowMargin + model_.WidthPx()) - 8.0f * s;
        const float field_b = static_cast<float>(kShadowMargin) + header - 4.0f * s;
        const float text_l = field_l + 34.0f * s;
        const float text_r = field_r - 8.0f * s;
        x = base_x_ + static_cast<int>(std::lround(text_l));
        y = base_y_ + y_offset_px + static_cast<int>(std::lround(field_t));
        w = std::max(40, static_cast<int>(std::lround(text_r - text_l)));
        cell_h = std::max(18, static_cast<int>(std::lround(field_b - field_t)));
    }
    int line_h = cell_h;
    if (edit_font_) {
        HDC hdc = GetDC(edit_);
        HFONT old = static_cast<HFONT>(SelectObject(hdc, edit_font_));
        TEXTMETRICW tm{};
        GetTextMetricsW(hdc, &tm);
        SelectObject(hdc, old);
        ReleaseDC(edit_, hdc);
        line_h = std::max(1, static_cast<int>(tm.tmHeight));
    }
    line_h = std::min(line_h, cell_h);
    y += std::max(0, (cell_h - line_h) / 2);
    POINT client{x, y};
    ScreenToClient(hwnd_, &client);
    if (compositor_) compositor_->SetEditOpacity(edit_, present_alpha_ / 255.0f);
    SetWindowPos(edit_, HWND_TOP, client.x, client.y, w, line_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void FluentMenu::HideFilterEdit() {
    if (edit_ && IsWindow(edit_)) ShowWindow(edit_, SW_HIDE);
}

void FluentMenu::SyncFilterFromEdit() {
    if (animating_out_) return;
    const HWND edit = external_edit_ ? external_edit_ : edit_;
    if (!edit || !filter_fn_) return;
    const int length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(length) + 1, L'\0');
    text.resize(GetWindowTextW(edit, text.data(), length + 1));
    if (filter_query_ == text) return;
    filter_query_ = std::move(text);
    RefreshFilter();
}

LRESULT CALLBACK FluentMenu::ExternalFilterEditProc(HWND hwnd, UINT msg, WPARAM wParam,
        LPARAM lParam, UINT_PTR, DWORD_PTR data) {
    auto* self = reinterpret_cast<FluentMenu*>(data);
    if (msg == WM_IME_STARTCOMPOSITION) self->filter_composing_ = true;
    if (msg == WM_IME_ENDCOMPOSITION) self->filter_composing_ = false;
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && self->HandleFilterKey(msg, wParam))
        return 0;
    if (!self->filter_composing_ && msg == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE || wParam == VK_TAB))
        return 0;
    const auto result = DefSubclassProc(hwnd, msg, wParam, lParam);
    if (!self->filter_composing_ && (msg == WM_CHAR || msg == WM_SETTEXT || msg == WM_PASTE || msg == WM_CUT ||
        msg == WM_CLEAR || msg == WM_UNDO || msg == WM_KEYDOWN || msg == WM_IME_ENDCOMPOSITION))
        self->SyncFilterFromEdit();
    return result;
}

LRESULT CALLBACK FluentMenu::FilterEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                            UINT_PTR, DWORD_PTR dwRefData) {
    auto* self = reinterpret_cast<FluentMenu*>(dwRefData);
    if (!self) return DefSubclassProc(hwnd, msg, wParam, lParam);
    // Menu-specific: IME state, navigation keys and live filtering.
    if (msg == WM_IME_STARTCOMPOSITION) self->filter_composing_ = true;
    if (msg == WM_IME_ENDCOMPOSITION) self->filter_composing_ = false;
    if ((msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) && !self->filter_composing_ &&
        (wParam == VK_ESCAPE || wParam == VK_UP || wParam == VK_DOWN || wParam == VK_RETURN)) {
        self->HandleFilterKey(msg, wParam);
        return 0;
    }
    if (msg == WM_CHAR && (wParam == VK_RETURN || wParam == VK_ESCAPE)) return 0;
    // Share selection, caret presentation and native fallback with other editors.
    LRESULT result = 0;
    if (!self->compositor_) {
        result = DefSubclassProc(hwnd, msg, wParam, lParam);
    } else {
        const D2D1_COLOR_F fg = ChildEditColor(ChildEditTextColor(self->dark_));
        const D2D1_COLOR_F bg = ChildEditColor(ChildEditBackColor(self->dark_));
        IDWriteTextFormat* format = self->compositor_->TextFormat();
        if (!HandleChildEditMessage(*self->compositor_, format, fg, bg, ChildEditBackBrush(self->edit_brush_),
                                    hwnd, msg, wParam, lParam, result)) {
            result = DefPresentedChildEditProc(*self->compositor_, format, fg, bg, hwnd, msg, wParam, lParam);
        }
    }
    // Delete has no WM_CHAR; every message that can change the text resyncs
    // (SyncFilterFromEdit returns early when nothing changed).
    if (!self->filter_composing_ &&
        (msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_PASTE || msg == WM_CUT || msg == WM_CLEAR ||
         msg == WM_UNDO || msg == WM_SETTEXT || msg == WM_IME_ENDCOMPOSITION))
        self->SyncFilterFromEdit();
    return result;
}

bool FluentMenu::AppendFilterChar(wchar_t ch) {
    if (!filter_fn_ || ch < 32 || ch == 127) return false;
    filter_query_.push_back(ch);
    RefreshFilter();
    return true;
}

void FluentMenu::PasteFilterText() {
    if (!filter_fn_ || !OpenClipboard(hwnd_ ? hwnd_ : owner_)) return;
    HANDLE data = GetClipboardData(CF_UNICODETEXT);
    if (data) {
        if (const wchar_t* text = static_cast<const wchar_t*>(GlobalLock(data))) {
            for (const wchar_t* p = text; *p; ++p) {
                if (*p >= 32 && *p != 127) filter_query_.push_back(*p);
            }
            GlobalUnlock(data);
            RefreshFilter();
        }
    }
    CloseClipboard();
}

bool FluentMenu::HandleFilterKey(UINT msg, WPARAM wParam) {
    if (filter_composing_) return false;
    if (!filter_fn_ || animating_out_) return false;
    if (msg == WM_CHAR || msg == WM_SYSCHAR)
        return AppendFilterChar(static_cast<wchar_t>(wParam));
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return false;

    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrl && wParam == VK_TAB) {
        result_ = 0;
        forward_tab_key_ = true;
        BeginDismiss();
        return true;
    }
    if (wParam == VK_ESCAPE) {
        result_ = 0;
        BeginDismiss();
        return true;
    }
    if (wParam == VK_DOWN || wParam == VK_UP) {
        StopScroll();
        int next = hover_row_ < 0
            ? model_.FirstEnabled()
            : model_.NextEnabled(hover_row_, wParam == VK_DOWN ? 1 : -1);
        UpdateHover(next);
        return true;
    }
    if (wParam == VK_RETURN) {
        if (hover_row_ >= 0) {
            int cmd = InvokeRow(hover_row_);
            if (cmd != 0) InvokeCommand(cmd);
        } else {
            filter_committed_ = true;
            result_ = 0;
            BeginDismiss();
        }
        return true;
    }
    if (wParam == VK_BACK) {
        if (edit_ || external_edit_) return false;
        if (!filter_query_.empty()) {
            filter_query_.pop_back();
            RefreshFilter();
        }
        return true;
    }
    if (ctrl && (wParam == L'V' || wParam == L'v')) {
        if (edit_ || external_edit_) return false;
        PasteFilterText();
        return true;
    }
    return false;
}

void FluentMenu::RevealSubRow(int depth) {
    auto& flyout = *flyouts_[depth];
    flyout.scroll_motion.Reset();
    if (flyout.hover >= 0) {
        const float top = flyout.model.RowTopPx(flyout.hover);
        const float bottom = top + flyout.model.RowHeightPx(flyout.hover);
        if (top < flyout.scroll_y) flyout.scroll_y = top;
        if (bottom > flyout.scroll_y + flyout.body_height)
            flyout.scroll_y = bottom - flyout.body_height;
        flyout.scroll_y = std::clamp(flyout.scroll_y, 0.0f,
            std::max(0.0f, flyout.model.HeightPx() - flyout.body_height));
    }
}

bool FluentMenu::HandleMenuKey(WPARAM key) {
    aim_ = {};
    if (filter_fn_ || !open_ || animating_out_) return false;
    if (key == VK_UP || key == VK_DOWN || key == VK_LEFT || key == VK_RIGHT || key == VK_RETURN || key == VK_ESCAPE)
        StopScroll();
    const int depth = open_flyouts_ - 1;
    const auto& current_model = depth >= 0 ? flyouts_[depth]->model : model_;
    const int current_row = depth >= 0 ? flyouts_[depth]->hover : hover_row_;
    const int current_choice = depth >= 0 ? flyouts_[depth]->hover_swatch : hover_swatch_;
    const auto* group = current_model.At(current_row);
    if (depth < 0 && group && group->enabled && group->context_command &&
        (key == VK_APPS || (key == VK_F10 && GetKeyState(VK_SHIFT) < 0))) {
        InvokeCommand(group->context_command);
        return true;
    }
    if (depth < 0 && group && group->enabled && SwatchStripHasGlyphs(*group) &&
        (key == VK_LEFT || key == VK_RIGHT || (key == VK_RETURN && current_choice >= 0))) {
        const int last = static_cast<int>(group->quick_swatches.size()) - 1;
        if (key == VK_RETURN) {
            if (current_choice <= last) InvokeCommand(group->quick_swatches[current_choice].command);
        } else {
            const int choice = current_choice < 0 ? 0 :
                std::clamp(current_choice + (key == VK_RIGHT ? 1 : -1), 0, last);
            UpdateHover(current_row, choice);
        }
        return true;
    }
    if (group && group->enabled && !group->choices.empty() &&
        (key == VK_LEFT || key == VK_RIGHT || key == VK_RETURN ||
            (group->choice_slider && (key == VK_HOME || key == VK_END)))) {
        const int end = static_cast<int>(group->choices.size()) - 1;
        const int current = current_choice >= 0 ? current_choice : group->selected_choice;
        const int choice = key == VK_HOME ? 0 : key == VK_END ? end
            : std::clamp(current + (key == VK_RIGHT ? 1 : key == VK_LEFT ? -1 : 0), 0, end);
        const int command = group->choices[choice].command;
        const bool invoke = key == VK_RETURN || (group->choice_slider && choice != group->selected_choice);
        if (depth >= 0) {
            flyouts_[depth]->hover_swatch = choice;
            if (RenderSub(depth)) PresentSub(present_alpha_, depth);
        } else {
            UpdateHover(current_row, choice);
        }
        if (invoke) InvokeCommand(command);
        return true;
    }
    if (depth >= 0 && (key == VK_ESCAPE || key == VK_LEFT)) {
        const int parent_row = flyouts_[depth]->parent_row;
        if (depth == 0) hover_row_ = parent_row;
        else flyouts_[depth - 1]->hover = parent_row;
    }
    if (key == VK_ESCAPE) {
        if (depth >= 0) CloseSubmenu(depth);
        else {
            result_ = 0;
            BeginDismiss();
        }
        return true;
    }
    if (key == VK_LEFT) {
        if (depth < 0) return false;
        CloseSubmenu(depth);
        return true;
    }
    auto& model = depth >= 0 ? flyouts_[depth]->model : model_;
    const int hover = depth >= 0 ? flyouts_[depth]->hover : hover_row_;
    if (key == VK_UP || key == VK_DOWN) {
        sub_pending_row_ = -1;
        const int next = hover < 0 ? model.FirstEnabled() : model.NextEnabled(hover, key == VK_DOWN ? 1 : -1);
        if (depth >= 0) {
            flyouts_[depth]->hover = next;
            flyouts_[depth]->hover_swatch = -1;
            RevealSubRow(depth);
            if (RenderSub(depth)) PresentSub(present_alpha_, depth);
        } else {
            const auto* row = model.At(next);
            UpdateHover(next, row && SwatchStripHasGlyphs(*row) ? 0 : -1);
        }
        return true;
    }
    if (key != VK_RIGHT && key != VK_RETURN) return false;
    const auto* item = model.At(hover);
    if (item && item->enabled && !item->children.empty()) {
        OpenSubmenu(hover, depth + 1);
        if (open_flyouts_ > depth + 1) {
            auto& child = *flyouts_[depth + 1];
            child.hover = child.model.FirstEnabled();
            RevealSubRow(depth + 1);
            if (RenderSub(depth + 1)) PresentSub(present_alpha_, depth + 1);
        }
    } else if (key == VK_RETURN && item && item->enabled) {
        const int command = item->command;
        if (command) InvokeCommand(command);
    }
    return true;
}

bool FluentMenu::AnimationsEnabled() const {
    if (motion_override_ >= 0) return motion_override_ != 0;
    BOOL enabled = TRUE;
    SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0);
    return enabled && !IsHighContrast();
}

void FluentMenu::BeginDismiss() {
    aim_ = {};
    if (!open_ || animating_out_) return;
    StopScroll();
    UpdateTooltip(-1);
    sub_pending_row_ = -1;
    if (!AnimationsEnabled()) { Dismiss(); return; }
    dismiss_alpha_ = present_alpha_;
    dismiss_offset_ = present_offset_;
    animating_out_ = true;
    anim_start_ = AnimationTimeMs();
}

bool FluentMenu::TickAnimation() {
    if (!open_ || !hwnd_) return false;
    if (!AnimationsEnabled()) {
        if (animating_out_) Dismiss();
        else if (present_alpha_ != 255 || present_offset_ != 0) Present(255, 0);
        return false;
    }
    const uint64_t now = AnimationTimeMs();
    const float elapsed = static_cast<float>(now >= anim_start_ ? now - anim_start_ : 0);
    if (animating_out_) {
        const float t = std::clamp(elapsed / kMenuExitMs, 0.0f, 1.0f);
        if (t >= 1) { Dismiss(); return false; }
        const float progress = t * t;
        const float target_offset = retract_on_dismiss_ || external_edit_
            ? -fluent::motion::MenuTravelDip * scale_ : static_cast<float>(dismiss_offset_);
        const int offset = static_cast<int>(std::lround(
            dismiss_offset_ + (target_offset - dismiss_offset_) * progress));
        Present(static_cast<BYTE>(std::lround(dismiss_alpha_ * (1 - progress))), offset);
        return true;
    }
    const float t = std::clamp(elapsed / kMenuEnterMs, 0.0f, 1.0f);
    const float eased = 1 - (1 - t) * (1 - t) * (1 - t);
    if (t < 1) {
        const float travel = (anchor_to_rect_ && filter_fn_ && !external_edit_) ? 0.0f : fluent::motion::MenuTravelDip * scale_;
        Present(static_cast<BYTE>(std::lround(255 * eased)),
            static_cast<int>(std::lround(-travel * (1 - eased))));
        return true;
    }
    if (present_alpha_ != 255 || present_offset_ != 0) Present(255, 0);
    return false;
}

bool FluentMenu::TickSliderReveal(uint64_t now) {
    if (!slider_reveal_.Pending() || animating_out_) return false;
    const float previous = slider_reveal_.value;
    const bool expanding = slider_reveal_.target > 0.0f;
    slider_reveal_.Tick(expanding, now, AnimationsEnabled(), expanding ? kMenuEnterMs : kMenuExitMs);
    if (slider_reveal_.value != previous) {
        model_.SetSliderReveal(slider_reveal_.value);
        LayoutWindow(popup_pt_, false);
        if (Render()) PresentCurrent();
    }
    return slider_reveal_.Pending();
}

void FluentMenu::StopScroll() {
    scroll_motion_.Reset();
    for (auto& flyout : flyouts_) flyout->scroll_motion.Reset();
}

bool FluentMenu::TickScroll(uint64_t now) {
    if (!open_ || animating_out_) return false;
    const bool animate = AnimationsEnabled();
    const bool main_changed = scroll_motion_.Tick(scroll_y_,
        std::max(0.0f, model_.HeightPx() - BodyHeightPx()), now, animate);
    if (main_changed && Render()) PresentCurrent();
    bool pending = scroll_motion_.Pending();
    for (int depth = 0; depth < open_flyouts_; ++depth) {
        auto& flyout = *flyouts_[depth];
        if (flyout.scroll_motion.Tick(flyout.scroll_y,
                std::max(0.0f, flyout.model.HeightPx() - flyout.body_height), now, animate) && RenderSub(depth))
            PresentSub(present_alpha_, depth);
        pending |= flyout.scroll_motion.Pending();
    }
    return pending;
}

int FluentMenu::RunModalLoop() {
    MSG msg{};
    while (open_) {
        const auto now = AnimationTimeMs();
        const bool scrolling = TickScroll(now);
        const bool resizing = TickSliderReveal(now);
        const bool animating = TickAnimation() || scrolling || resizing;
        if (!open_) break;
        ExpireHover(AnimationTimeMs());
        // Hover-to-open flyout delay (like native menus).
        if (open_ && !animating_out_ && sub_pending_row_ >= 0) {
            const double dwell = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - sub_pending_since_).count();
            if (dwell >= 200.0) {
                const int r = sub_pending_row_;
                sub_pending_row_ = -1;
                const int depth = sub_pending_depth_;
                const int hover = depth == 0 ? hover_row_ :
                    depth <= open_flyouts_ ? flyouts_[depth - 1]->hover : -1;
                if (r == hover) OpenSubmenu(r, depth);
            }
        }
        // Frame deadlines include drawing time and follow the monitor refresh rate.
        const bool scheduled = animating && frame_scheduler_.Request(hwnd_);
        if (!animating) frame_scheduler_.Cancel();
        DWORD interval = (animating && !scheduled) || sub_pending_row_ >= 0 || topmost_ ? 16 : 100;
        if (aim_.deadline) {
            const auto now_ms = AnimationTimeMs();
            interval = std::min(interval, static_cast<DWORD>(aim_.deadline > now_ms ? aim_.deadline - now_ms : 0));
        }
        DWORD wait = MsgWaitForMultipleObjectsEx(0, nullptr, interval, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        (void)wait;
        if (topmost_ && open_ && !animating_out_ &&
            ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON)) & 0x8000)) {
            // A press over the foreign overlay never reaches this thread's
            // queue; treat it like any other click outside the palette.
            POINT cursor{};
            GetCursorPos(&cursor);
            const HWND under = WindowFromPoint(cursor);
            if (under && !IsPaletteHwnd(under) &&
                GetWindowThreadProcessId(under, nullptr) != GetCurrentThreadId()) {
                RequestDismiss();
            }
        }
        const uint64_t dispatch_started = AnimationTimeMs();
        bool dispatched = false;
        // Owner completions can keep the queue busy throughout a menu transition.
        while (open_ && (!dispatched || !(animating || animating_out_) ||
                AnimationTimeMs() - dispatch_started < 8) &&
                PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            dispatched = true;
            if (msg.message == WM_QUIT) {
                open_ = false;
                PostQuitMessage((int)msg.wParam);
                break;
            }
            bool swallow = false;
            if (opening_left_button_down_ && msg.message == WM_LBUTTONUP) {
                opening_left_button_down_ = false;
                if (IsPaletteHwnd(msg.hwnd)) continue;
            }
            if (animating_out_ && external_edit_ && msg.hwnd == external_edit_) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
                continue;
            }
            // Replay outside clicks only after TrackPopup has unwound. Opening
            // another toolbar menu from this loop would reuse its live state.
            if (animating_out_ &&
                ((msg.message >= WM_MOUSEFIRST && msg.message <= WM_MOUSELAST) ||
                 (msg.message >= WM_NCMOUSEMOVE && msg.message <= WM_NCMBUTTONDBLCLK))) {
                if (!IsPaletteHwnd(msg.hwnd)) deferred_clicks_.push_back(msg);
                continue;
            }
            if (animating_out_ && msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST) continue;
            if (open_ && !animating_out_) {
                switch (msg.message) {
                case WM_MOUSEWHEEL:
                    if (SubmenuDepth(msg.hwnd) >= 0 || max_visible_rows_ > 0) {
                        SendMessageW(SubmenuDepth(msg.hwnd) >= 0 ? msg.hwnd : hwnd_, WM_MOUSEWHEEL, msg.wParam, msg.lParam);
                        swallow = true;
                    }
                    break;
                case WM_KEYDOWN:
                case WM_SYSKEYDOWN:
                    if (HandleFilterKey(msg.message, msg.wParam)) {
                        swallow = true;
                    } else if (HandleMenuKey(msg.wParam)) {
                        swallow = true;
                    } else if (filter_fn_ && !edit_ && !external_edit_) {
                        msg.hwnd = hwnd_;
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                        swallow = true;
                    }
                    break;
                case WM_KEYUP:
                case WM_SYSKEYUP:
                    if (filter_fn_ && !edit_ && !external_edit_) swallow = true;
                    break;
                case WM_CHAR:
                case WM_SYSCHAR:
                    if (!edit_ && !external_edit_ && HandleFilterKey(msg.message, msg.wParam)) swallow = true;
                    break;
                case WM_LBUTTONDOWN:
                case WM_LBUTTONDBLCLK:
                case WM_RBUTTONDOWN:
                case WM_MBUTTONDOWN:
                case WM_NCLBUTTONDOWN:
                case WM_NCRBUTTONDOWN:
                    if (!IsPaletteHwnd(msg.hwnd)) {
                        if (msg.message == WM_LBUTTONDOWN || msg.message == WM_LBUTTONDBLCLK) {
                            POINT point{GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam)};
                            ClientToScreen(msg.hwnd, &point);
                            swallow = PtInRect(&toggle_rect_, point) != FALSE;
                        }
                        toggle_rect_ = {};
                        result_ = 0;
                        if (!swallow) deferred_clicks_.push_back(msg);
                        swallow = true;
                        BeginDismiss();
                    }
                    break;
                case WM_ACTIVATE:
                    if (msg.hwnd == owner_ && LOWORD(msg.wParam) == WA_INACTIVE) {
                        HWND newly = reinterpret_cast<HWND>(msg.lParam);
                        if (!IsPaletteHwnd(newly)) {
                            RequestDismiss();
                        }
                    }
                    break;
                default:
                    break;
                }
            }
            if (!swallow) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            // A click can start slider motion in a batch that began idle.
            if (!animating && !animating_out_ && slider_reveal_.Pending()) break;
        }
    }
    frame_scheduler_.Cancel();
    HideSubWindow();
    if (hwnd_ && IsWindow(hwnd_)) ShowWindow(hwnd_, SW_HIDE);
    HideFilterEdit();
    backdrop_source_.Reset();
    surf_.backdrop.Reset();
    return result_;
}

int FluentMenu::TrackToolbarPopup(POINT screen_pt, std::vector<FluentMenuItem> items,
                                  PathIconProvider path_icon, CommandFn on_command) {
    if (open_) return 0;
    path_icon_ = std::move(path_icon);
    retract_on_dismiss_ = true;
    const int command = TrackPopup(screen_pt, std::move(items), nullptr, false, std::move(on_command));
    retract_on_dismiss_ = false;
    path_icon_ = {};
    return command;
}

int FluentMenu::TrackDropdown(RECT control_rect, std::vector<FluentMenuItem> items, CommandFn command) {
    SetDropdownRect(control_rect);
    SetToggleRect(control_rect);
    for (auto& item : items) {
        if (item.checked) item.glyph = L"\xE73E";
    }
    return TrackToolbarPopup({control_rect.left, control_rect.bottom}, std::move(items), {}, std::move(command));
}

int FluentMenu::TrackPopup(POINT screen_pt, std::vector<FluentMenuItem> items,
                           FilterFn filter, bool top_center, CommandFn command) {
    if (open_) return 0;
    opening_left_button_down_ = (GetKeyState(VK_LBUTTON) & 0x8000) != 0;
    if (owner_ && IsWindow(owner_))
        SetScale(static_cast<float>(pulse::compat::WindowDpi(owner_)) / 96.0f);
    deferred_clicks_.clear();
    if (!EnsureWindow()) {
        toggle_rect_ = {};
        dropdown_ = false;
        external_edit_ = nullptr;
        max_visible_rows_ = 0;
        return 0;
    }
    HideSubWindow(); // stale flyout state from the previous invocation
    surf_.backdrop.Reset();
    backdrop_source_.Reset();
    filter_fn_ = std::move(filter);
    command_fn_ = std::move(command);
    filter_query_ = initial_filter_text_;
    filter_committed_ = false;
    filter_composing_ = false;
    forward_tab_key_ = false;
    popup_pt_ = screen_pt;
    top_center_ = top_center;
    scroll_y_ = 0.0f;
    scroll_motion_.Reset();
    slider_reveal_ = {};
    body_limit_px_ = 0.0f;
    if (items.empty() && !filter_fn_) {
        toggle_rect_ = {};
        dropdown_ = false;
        external_edit_ = nullptr;
        max_visible_rows_ = 0;
        return 0;
    }
    const float minW = filter_fn_
        ? (filter_min_width_ > 0.0f ? filter_min_width_ : 440.0f) * scale_
        : dropdown_ ? static_cast<float>(dropdown_rect_.right - dropdown_rect_.left) : 0.0f;
    model_.SetItems(std::move(items));
    model_.Layout(compositor_->DwriteFactory(), scale_, minW, compositor_);
    hover_row_ = hover_first_on_open_ ? model_.FirstEnabled() : -1;
    hover_swatch_ = -1;
    result_ = 0;
    animating_out_ = false;
    LayoutWindow(screen_pt);
    if (!Render()) {
        toggle_rect_ = {};
        backdrop_source_.Reset();
        external_edit_ = nullptr;
        max_visible_rows_ = 0;
        ShowWindow(hwnd_, SW_HIDE);
        anchor_to_rect_ = false;
        dropdown_ = false;
        hover_first_on_open_ = true;
        select_all_on_open_ = true;
        return 0;
    }
    open_ = true;
    anim_start_ = AnimationTimeMs();
    const int slide = !AnimationsEnabled() || (anchor_to_rect_ && filter_fn_ && !external_edit_)
        ? 0 : (int)std::lround(-fluent::motion::MenuTravelDip * scale_);
    Present(AnimationsEnabled() ? 0 : 255, slide);
    if (external_edit_) {
        HideFilterEdit();
        SetWindowSubclass(external_edit_, ExternalFilterEditProc, 2, reinterpret_cast<DWORD_PTR>(this));
    } else if (filter_fn_ && EnsureFilterEdit()) {
        SetWindowTextW(edit_, filter_query_.c_str());
        PlaceFilterEdit(slide);
        SetForegroundWindow(GetAncestor(edit_, GA_ROOT));
        SetFocus(edit_);
        if (select_all_on_open_) {
            SendMessageW(edit_, EM_SETSEL, 0, -1);
        } else {
            const int len = GetWindowTextLengthW(edit_);
            SendMessageW(edit_, EM_SETSEL, len, len);
        }
    } else {
        HideFilterEdit();
    }
    const int popup_result = RunModalLoop();
    command_fn_ = nullptr;
    if (external_edit_) RemoveWindowSubclass(external_edit_, ExternalFilterEditProc, 2);
    external_edit_ = nullptr;
    UpdateTooltip(-1);
    initial_filter_text_.clear();
    filter_min_width_ = 0.0f;
    max_visible_rows_ = 0;
    scroll_y_ = 0.0f;
    scroll_motion_.Reset();
    anchor_to_rect_ = false;
    dropdown_ = false;
    toggle_rect_ = {};
    hover_first_on_open_ = true;
    select_all_on_open_ = true;
    // Queue only after the modal loop has unwound, avoiding nested tab changes.
    if (forward_tab_key_ && owner_) PostMessageW(owner_, WM_KEYDOWN, VK_TAB, 0);
    auto deferred_clicks = std::move(deferred_clicks_);
    deferred_clicks_.clear();
    for (const auto& click : deferred_clicks)
        if (IsWindow(click.hwnd)) PostMessageW(click.hwnd, click.message, click.wParam, click.lParam);
    return popup_result;
}

void FluentMenu::RefreshFilter() {
    if (!filter_fn_ || !compositor_) return;
    auto items = filter_fn_(filter_query_);
    scroll_y_ = 0.0f;
    scroll_motion_.Reset();
    UpdateTooltip(-1);
    if (items.empty()) {
        FluentMenuItem none;
        none.text = filter_query_.empty() ? pulse::l10n::Get(pulse::l10n::StringId::MenuTypeSearch).c_str() : pulse::l10n::Get(pulse::l10n::StringId::MenuNoMatch).c_str();
        none.enabled = false;
        items.push_back(std::move(none));
    }
    model_.SetItems(std::move(items));
    model_.Layout(compositor_->DwriteFactory(), scale_,
                  (filter_min_width_ > 0.0f ? filter_min_width_ : 440.0f) * scale_, compositor_);
    hover_row_ = (external_edit_ || hover_first_on_open_) ? model_.FirstEnabled() : -1;
    hover_swatch_ = -1;
    LayoutWindow(popup_pt_);
    if (Render()) PresentCurrent();
    // Refresh only the results; a cached internal editor may be hidden while
    // an external search field owns input, selection and IME composition.
}

void FluentMenu::RequestFilterRefresh() {
    if (hwnd_ && open_) PostMessageW(hwnd_, WM_APP, 0, 0);
}

bool FluentMenu::ReplaceFilterItems(std::vector<FluentMenuItem> items) {
    if (!open_ || animating_out_ || !filter_fn_ || !compositor_ || items.empty()) return false;
    StopScroll();
    const int previous_row = hover_row_;
    const auto* previous = model_.At(previous_row);
    const std::wstring text = previous ? previous->text : std::wstring{};
    const std::wstring tooltip = previous ? previous->tooltip : std::wstring{};
    const std::wstring shortcut = previous ? previous->shortcut : std::wstring{};
    const float width = static_cast<float>(model_.WidthPx());
    UpdateTooltip(-1);
    HideSubWindow();
    model_.SetItems(std::move(items));
    model_.Layout(compositor_->DwriteFactory(), scale_, width, compositor_);
    scroll_y_ = std::clamp(scroll_y_, 0.0f,
        std::max(0.0f, static_cast<float>(model_.HeightPx()) - BodyHeightPx()));
    hover_row_ = -1;
    hover_swatch_ = -1;
    if (previous_row >= 0) {
        for (int i = 0; i < model_.Count(); ++i) {
            const auto* item = model_.At(i);
            if (item->enabled && item->text == text && item->tooltip == tooltip && item->shortcut == shortcut) {
                hover_row_ = i;
                break;
            }
        }
        if (hover_row_ < 0) hover_row_ = model_.NextEnabled(std::min(previous_row, model_.Count()) - 1, 1);
    }
    if (Render()) PresentCurrent();
    return true;
}

void FluentMenu::RefreshSubmenus() {
    aim_ = {};
    StopScroll();
    // Resolve each parent against the newly accepted tree before refreshing its
    // copy. Never retain pointers into a model across SetItems/ReplaceItems.
    sub_pending_row_ = -1;
    for (int depth = 0; depth < open_flyouts_; ++depth) {
        auto& flyout = *flyouts_[depth];
        const auto& parent_model = depth == 0 ? model_ : flyouts_[depth - 1]->model;
        const FluentMenuItem* parent = parent_model.At(flyout.parent_row);
        if (!parent || parent->text != flyout.parent_text) {
            int match = -1;
            for (int row = 0; row < parent_model.Count(); ++row) {
                if (parent_model.At(row)->text != flyout.parent_text) continue;
                if (match >= 0) { match = -1; break; }
                match = row;
            }
            flyout.parent_row = match;
            parent = parent_model.At(match);
        }
        if (!parent || !parent->enabled || parent->children.empty()) {
            HideSubWindow(depth);
            break;
        }
        const auto* hovered = flyout.model.At(flyout.hover);
        const std::wstring hover_text = hovered ? hovered->text : std::wstring{};
        if (!flyout.model.PatchCommands(parent->children)) {
            flyout.model.SetItems(parent->children);
            flyout.model.Layout(compositor_->DwriteFactory(), scale_, 0, compositor_);
            flyout.hover = -1;
            for (int row = 0; row < flyout.model.Count(); ++row) {
                const auto* item = flyout.model.At(row);
                if (!hover_text.empty() && item->text == hover_text && item->enabled) {
                    flyout.hover = row;
                    break;
                }
            }
        }
        if (const auto* item = flyout.model.At(flyout.hover); item && !item->enabled) flyout.hover = -1;
        flyout.hover_swatch = -1;
        PositionSubmenu(true, depth);
        RevealSubRow(depth);
    }
    for (int depth = 0; depth < open_flyouts_; ++depth)
        if (RenderSub(depth)) PresentSub(present_alpha_, depth);
}

bool FluentMenu::ReplaceItems(std::vector<FluentMenuItem> items) {
    if (!open_ || animating_out_ || filter_fn_ || !compositor_ || items.empty()) return false;
    const auto slider = std::ranges::find_if(items, [](const auto& item) { return item.choice_slider; });
    const auto* previous_slider = slider == items.end() ? nullptr :
        model_.At(static_cast<int>(slider - items.begin()));
    const bool retain_slider = previous_slider && previous_slider->choice_slider;
    const bool previous_open = retain_slider && previous_slider->enabled;
    if (retain_slider && !slider->enabled) slider->selected_choice = previous_slider->selected_choice;
    const auto* previous_hover = model_.At(hover_row_);
    const std::wstring hover_text = previous_hover ? previous_hover->text : std::wstring{};
    bool enabled_changed = false;
    for (int row = 0; row < model_.Count() && static_cast<size_t>(row) < items.size(); ++row)
        enabled_changed |= model_.At(row)->enabled != items[static_cast<size_t>(row)].enabled;
    const bool patched = model_.PatchCommands(items);
    // Rebinding commands leaves the existing pixels and animation state intact.
    if (patched && !enabled_changed && open_flyouts_ == 0) return true;
    if (!patched) {
        if (!model_.ReplaceLiveItems(items)) return false;
        model_.Layout(compositor_->DwriteFactory(), scale_, static_cast<float>(model_.WidthPx()), compositor_);
        if (retain_slider) {
            const auto now = AnimationTimeMs();
            if (!slider_reveal_.initialized)
                slider_reveal_.Tick(previous_open, now, false, kMenuEnterMs);
            slider_reveal_.Tick(slider->enabled, now, AnimationsEnabled(),
                slider_reveal_.target > 0.0f ? kMenuEnterMs : kMenuExitMs);
            model_.SetSliderReveal(slider_reveal_.value);
        }
        hover_row_ = -1;
        for (int row = 0; row < model_.Count(); ++row)
            if (!hover_text.empty() && model_.At(row)->text == hover_text && model_.At(row)->enabled) hover_row_ = row;
        LayoutWindow(popup_pt_, !retain_slider);
    }
    if (const auto* hovered = model_.At(hover_row_); hovered && !hovered->enabled) hover_row_ = -1;
    UpdateTooltip(-1);
    RefreshSubmenus();
    if (Render()) PresentCurrent();
    return true;
}

bool FluentMenu::UpdateCommandState(int command, const std::wstring& text, bool enabled) {
    if (!open_ || animating_out_ || !compositor_) return false;
    const float fixed_width = static_cast<float>(model_.WidthPx());
    if (!model_.UpdateCommandState(command, text, enabled)) return false;
    UpdateTooltip(-1);
    model_.Layout(compositor_->DwriteFactory(), scale_, fixed_width, compositor_);
    if (const auto* item = model_.At(hover_row_); item && !item->enabled) hover_row_ = -1;
    RefreshSubmenus();
    if (Render()) PresentCurrent();
    return true;
}

void FluentMenu::DismissForDeactivation(HWND activated) {
    if (activated && (activated == owner_ || IsPaletteHwnd(activated))) return;
    RequestDismiss();
}

void FluentMenu::RequestDismiss() {
    result_ = 0;
    BeginDismiss();
}

void FluentMenu::Dismiss() {
    frame_scheduler_.Cancel();
    StopScroll();
    if (!open_) return;
    if (slider_drag_row_ >= 0) {
        slider_drag_row_ = -1;
        if (GetCapture() == hwnd_) ReleaseCapture();
    }
    UpdateTooltip(-1);
    HideFilterEdit();
    HideSubWindow();
    open_ = false;
    animating_out_ = false;
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
    backdrop_source_.Reset();
    surf_.backdrop.Reset();
}

bool FluentMenu::SaveDebugSnapshot(const wchar_t* png_path,
                                   std::vector<FluentMenuItem> items, int hover_row) {
    if (!compositor_ || items.empty()) return false;
    model_.SetItems(std::move(items));
    model_.Layout(compositor_->DwriteFactory(), scale_, dropdown_
        ? static_cast<float>(dropdown_rect_.right - dropdown_rect_.left) : filter_min_width_ * scale_, compositor_);
    hover_row_ = hover_row;
    hover_swatch_ = -1;
    snapshot_ = true;
    const bool rendered = Render();
    snapshot_ = false;
    if (!rendered) return false;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&wic))))
        return false;
    ComPtr<IWICStream> stream;
    wic->CreateStream(&stream);
    if (!stream.get() || FAILED(stream->InitializeFromFilename(png_path, GENERIC_WRITE)))
        return false;
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))) return false;
    if (FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(&frame, nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    if (FAILED(frame->SetSize((UINT)surf_.w, (UINT)surf_.h))) return false;
    // The layered-window DIB contains premultiplied alpha. Tell WIC that
    // explicitly; treating it as straight BGRA darkens thin CJK/icon strokes
    // in visual-regression PNGs and makes them appear partially clipped.
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppPBGRA;
    if (FAILED(frame->SetPixelFormat(&format))) return false;
    if (FAILED(frame->WritePixels((UINT)surf_.h, (UINT)surf_.w * 4,
                                  (UINT)surf_.w * 4 * (UINT)surf_.h,
                                  static_cast<BYTE*>(surf_.bits))))
        return false;
    if (FAILED(frame->Commit())) return false;
    return SUCCEEDED(encoder->Commit());
}

} // namespace pulse::ui
