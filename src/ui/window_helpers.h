// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "FluentTokens.h"
#include "dialog_lifecycle.h"
#include "fluent_components.h"
#include "ui_compositor.h"

#include <d2d1.h>
#include <windows.h>

namespace pulse::ui {

float ScaleDip(float scale, float value);
D2D1_RECT_F DipRect(float scale, float x, float y, float width, float height);
bool ContainsRect(const D2D1_RECT_F& rect, float x, float y);

LRESULT BorderlessHitTest(HWND hwnd, LPARAM lparam, float title_height,
                          const D2D1_RECT_F& client_buttons);
bool ApplyBackdrop(HWND hwnd, bool dark);
void CenterOwnedWindow(HWND hwnd, HWND owner, int width, int height,
                       bool clamp_to_work_area = true);

bool PrepareDialogSurface(Compositor& compositor, fluent::Painter& painter, float scale);
void BeginSurface(Compositor& compositor, fluent::Painter& painter,
                  const Theme& theme, bool dark, bool high_contrast,
                  bool backdrop_enabled, float scale);
void EndSurface(Compositor& compositor);

D2D1_RECT_F DialogCloseRect(float width, float scale);
void DrawDialogHeader(Compositor& compositor, fluent::Painter& painter,
                      const Theme& theme, float scale, std::wstring_view title,
                      std::wstring_view glyph, const fluent::ControlState& close);
void DrawDialogFooter(Compositor& compositor, fluent::Painter& painter,
                      const Theme& theme, float top);
void LayoutDialogActions(fluent::Painter& painter, float scale, float width, float bottom,
                         std::wstring_view primary_text, std::wstring_view cancel_text,
                         D2D1_RECT_F& primary, D2D1_RECT_F& cancel);

} // namespace pulse::ui
