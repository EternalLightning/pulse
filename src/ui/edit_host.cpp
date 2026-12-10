// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "edit_host.h"
#include "file_name_edit_paste.h"
#include "edit_composition.h"
#include "dialog_lifecycle.h"
#include "edit_motion.h"
#include "edit_ime_transaction.h"
#include "FluentTokens.h"
#include "typography.h"
#include "../common/unique_resource.h"
#include <commctrl.h>
#include <algorithm>
#include <cwchar>
#include <string_view>
namespace pulse::ui {
namespace {
std::wstring ReadFileNameClipboard(HWND edit) {
    if (!OpenClipboard(edit)) return {};
    struct Close { void operator()(HWND) const { CloseClipboard(); } };
    const UniqueResource<HWND, nullptr, Close> clipboard(edit);
    const auto data = GetClipboardData(CF_UNICODETEXT);
    const auto* text = data ? static_cast<const wchar_t*>(GlobalLock(data)) : nullptr;
    if (!text) return {};
    struct Unlock { void operator()(HGLOBAL data) const { GlobalUnlock(data); } };
    const UniqueResource<HGLOBAL, nullptr, Unlock> lock(data);
    const auto* end = std::wmemchr(text, L'\0', GlobalSize(data) / sizeof(wchar_t));
    return end ? std::wstring(text, end) : std::wstring{};
}

constexpr wchar_t kNativeEdit[] = L"Pulse.NativeEditFallback";
constexpr wchar_t kPolicyNative[] = L"Pulse.NativeEditPolicy";
constexpr wchar_t kRestoreUploaded[] = L"Pulse.EditRestoreUploaded";
constexpr wchar_t kMigrating[] = L"Pulse.EditMigrating";
void RestoreNativeCaret(HWND hwnd) {
    if (GetFocus() != hwnd) return;
    GUITHREADINFO info{sizeof(info)};
    if (GetGUIThreadInfo(GetCurrentThreadId(), &info) && info.hwndCaret == hwnd) {
        // Custom mouse/paint paths can hide the system caret more than once.
        // Recreate it at the EDIT's current position to reset that hide count.
        const int width = (std::max)(1L, info.rcCaret.right - info.rcCaret.left);
        const int height = (std::max)(1L, info.rcCaret.bottom - info.rcCaret.top);
        if (CreateCaret(hwnd, nullptr, width, height)) SetCaretPos(info.rcCaret.left, info.rcCaret.top);
    }
    ShowCaret(hwnd);
}
bool CustomEdit(Compositor& compositor, HWND hwnd) {
    const bool custom = compositor.CustomEditEnabled() && !GetPropW(hwnd, kNativeEdit);
    if (GetPropW(hwnd, kMigrating)) return custom;
    const bool policy_native = GetPropW(hwnd, kPolicyNative) != nullptr;
    if (!custom && !policy_native) {
        compositor.RemoveEditSurface(hwnd);
        SetPropW(hwnd, kMigrating, reinterpret_cast<HANDLE>(1));
        DWORD flags = 0;
        if (!GetLayeredWindowAttributes(hwnd, nullptr, nullptr, &flags) || !(flags & LWA_ALPHA))
            SetPropW(hwnd, kRestoreUploaded, reinterpret_cast<HANDLE>(1));
        SetPropW(hwnd, kPolicyNative, reinterpret_cast<HANDLE>(1));
        SetLayeredWindowAttributes(hwnd, 0, DialogChildOpacity(hwnd, EditSurfaceOpacity(hwnd)), LWA_ALPHA);
        KillTimer(hwnd, kEditCaretTimer);
        KillTimer(hwnd, kEditMotionTimer);
        RemovePropW(hwnd, L"Pulse.EditMotionPending");
        RestoreNativeCaret(hwnd);
        InvalidateRect(hwnd, nullptr, TRUE);
        RemovePropW(hwnd, kMigrating);
    } else if (custom && policy_native) {
        SetPropW(hwnd, kMigrating, reinterpret_cast<HANDLE>(1));
        if (RemovePropW(hwnd, kRestoreUploaded)) {
            const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style & ~WS_EX_LAYERED);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, style | WS_EX_LAYERED);
        }
        RemovePropW(hwnd, kPolicyNative);
        if (GetFocus() == hwnd) {
            HideCaret(hwnd);
            compositor.SynchronizeEditSelection(hwnd, WM_SETFOCUS, 0, 0);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        RemovePropW(hwnd, kMigrating);
    }
    return custom;
}
bool PresentEdit(Compositor& compositor, HWND hwnd, IDWriteTextFormat* format,
    D2D1_COLOR_F foreground, D2D1_COLOR_F background) {
    // Layout runs before the host is shown; no surface can be presented yet.
    if (!IsWindowVisible(hwnd)) return false;
    bool force_failure = false;
#ifdef PULSE_WITH_SELFTEST
    force_failure = GetPropW(hwnd, L"Pulse.Test.LumaPresentFailure") != nullptr;
#endif
    if (!force_failure && compositor.PresentLumaEdit(hwnd, format, foreground, background)) return true;
    // Keep native EDIT input, selection and IME together if presentation fails.
    SetPropW(hwnd, kNativeEdit, reinterpret_cast<HANDLE>(1));
    compositor.RemoveEditSurface(hwnd);
    SetLayeredWindowAttributes(hwnd, 0, DialogChildOpacity(hwnd, EditSurfaceOpacity(hwnd)), LWA_ALPHA);
    KillTimer(hwnd, kEditCaretTimer);
    KillTimer(hwnd, kEditMotionTimer);
    RemovePropW(hwnd, L"Pulse.EditMotionPending");
    RestoreNativeCaret(hwnd);
    InvalidateRect(hwnd, nullptr, TRUE);
    return false;
}
}
bool HandleFileNamePaste(HWND edit, UINT message, WPARAM key,
                         std::wstring (*read_clipboard)(HWND)) {
    // The native edit can handle paste shortcuts internally instead of sending WM_PASTE.
    constexpr WPARAM ctrl_v = 0x16;
    if (message != WM_PASTE && !(message == WM_CHAR && key == ctrl_v) &&
        !(message == WM_KEYDOWN && key == VK_INSERT &&
          GetKeyState(VK_SHIFT) < 0 && GetKeyState(VK_CONTROL) >= 0)) return false;
    if (GetWindowLongPtrW(edit, GWL_STYLE) & ES_READONLY) return true;

    auto text = read_clipboard ? read_clipboard(edit) : ReadFileNameClipboard(edit);
    constexpr std::wstring_view line_breaks = L"\r\n\v\f\u0085\u2028\u2029";
    std::erase_if(text, [line_breaks](wchar_t ch) { return line_breaks.find(ch) != std::wstring_view::npos; });
    if (!text.empty())
        SendMessageW(edit, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text.c_str()));
    return true;
}

COLORREF ChildEditTextColor(bool dark) {
    return IsHighContrast() ? GetSysColor(COLOR_WINDOWTEXT)
                           : dark ? RGB(255, 255, 255) : RGB(26, 26, 26);
}
COLORREF ChildEditBackColor(bool dark) {
    return IsHighContrast() ? GetSysColor(COLOR_WINDOW)
                           : dark ? RGB(30, 30, 30) : RGB(255, 255, 255);
}
HBRUSH ChildEditBackBrush(HBRUSH themed) {
    return IsHighContrast() ? GetSysColorBrush(COLOR_WINDOW) : themed;
}
bool SynchronizeChildEditBackend(Compositor& compositor, HWND hwnd) {
    return hwnd && CustomEdit(compositor, hwnd);
}
bool PresentChildEdit(Compositor& compositor, IDWriteTextFormat* format,
    D2D1_COLOR_F foreground, D2D1_COLOR_F background, HWND hwnd) {
    if (!hwnd || !CustomEdit(compositor, hwnd)) return false;
    HideCaret(hwnd);
    return PresentEdit(compositor, hwnd, format, foreground, background);
}
bool HandleChildEditMessage(Compositor& compositor, IDWriteTextFormat* format,
    D2D1_COLOR_F foreground, D2D1_COLOR_F background, HBRUSH background_brush,
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT& result) {
    (void)background_brush;
    if (msg == DialogEditFadeMessage()) {
        if (wParam && !CustomEdit(compositor, hwnd)) {
            if (compositor.PresentNativeEdit(hwnd))
                SetPropW(hwnd, L"Pulse.DialogNativeEditSnapshot", reinterpret_cast<HANDLE>(1));
        } else if (!wParam && RemovePropW(hwnd, L"Pulse.DialogNativeEditSnapshot")) {
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE);
            compositor.RemoveEditSurface(hwnd);
        }
        result = 0;
        return true;
    }
    if (msg == WM_NCDESTROY) {
        compositor.RemoveEditSurface(hwnd);
        compositor.SynchronizeEditSelection(hwnd, msg, wParam, lParam);
        RemovePropW(hwnd, kNativeEdit);
        RemovePropW(hwnd, kPolicyNative);
        RemovePropW(hwnd, kRestoreUploaded);
        RemovePropW(hwnd, kMigrating);
        RemovePropW(hwnd, L"Pulse.EditOpacity");
        RemovePropW(hwnd, L"Pulse.DialogNativeEditSnapshot");
        return false;
    }
    if (msg == WM_WINDOWPOSCHANGED) compositor.SynchronizeEditSurface(hwnd);
    if (msg == typography::TextBackendChangedMessage()) {
        if (CustomEdit(compositor, hwnd) && IsWindowVisible(hwnd))
            PresentEdit(compositor, hwnd, format, foreground, background);
        result = 0;
        return true;
    }
    if (CustomEdit(compositor, hwnd) &&
        (msg == WM_PRINT || msg == WM_PRINTCLIENT || msg == WM_NCPAINT)) {
        result = 0;
        return true;
    }
    if (CustomEdit(compositor, hwnd) && msg == WM_ERASEBKGND) {
        result = 1;
        return true;
    }
    switch (msg) {
    case WM_LBUTTONDOWN: {
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
    case WM_CAPTURECHANGED:
        if (!CustomEdit(compositor, hwnd)) return false;
        result = compositor.CallLumaEditMouse(
            hwnd, msg, wParam, lParam, format);
        if (msg != WM_MOUSEMOVE || GetCapture() == hwnd) {
            PresentEdit(compositor, hwnd, format,
                                         foreground, background);
        }
        return true;
    }
    case WM_PAINT: {
        if (!CustomEdit(compositor, hwnd)) {
            if (!GetPropW(hwnd, L"Pulse.DialogNativeEditSnapshot")) return false;
            compositor.PresentNativeEdit(hwnd);
            ValidateRect(hwnd, nullptr);
            result = 0;
            return true;
        }
        HideCaret(hwnd);
        PresentEdit(compositor, hwnd, format, foreground, background);
        result = 0;
        return true;
    }
    case WM_SETFOCUS: {
        result = DefSubclassProc(hwnd, msg, wParam, lParam);
        if (CustomEdit(compositor, hwnd)) {
            HideCaret(hwnd);
            compositor.SynchronizeEditSelection(hwnd, msg, wParam, lParam);
            PresentEdit(compositor, hwnd, format,
                                         foreground, background);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return true;
    }
    case WM_KILLFOCUS:
        compositor.SynchronizeEditSelection(hwnd, msg, wParam, lParam);
        KillTimer(hwnd, kEditCaretTimer);
        return false;
    case WM_TIMER:
        if (wParam == kEditCaretTimer) {
            if (GetFocus() == hwnd && GetCapture() != hwnd && CustomEdit(compositor, hwnd)) {
                PresentEdit(compositor, hwnd, format,
                                             foreground, background);
            } else if (GetCapture() != hwnd) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            result = 0;
            return true;
        }
        return false;
    default:
        return false;
    }
}

LRESULT DefPresentedChildEditProc(Compositor& compositor, IDWriteTextFormat* format, D2D1_COLOR_F foreground, D2D1_COLOR_F background, HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    edit_ime::BeforeDefault(hwnd, msg, lParam);
    const bool changes_visual = msg == WM_SETTEXT || msg == EM_SETSEL || msg == EM_REPLACESEL ||
        msg == WM_KEYDOWN || msg == WM_CHAR || msg == WM_CUT || msg == WM_PASTE ||
        msg == WM_CLEAR || msg == WM_UNDO || msg == EM_UNDO || msg == WM_IME_COMPOSITION ||
        msg == WM_IME_ENDCOMPOSITION || msg == WM_SETFONT || msg == WM_SIZE || msg == EM_SETMARGINS ||
        msg == EM_SETCUEBANNER || msg == EM_SETPASSWORDCHAR;
    const bool custom_paint = changes_visual && CustomEdit(compositor, hwnd) && IsWindowVisible(hwnd);
    const bool suppress_native = custom_paint && !compositor.UsesComposedEdits(hwnd);
    if (suppress_native) SendMessageW(hwnd, WM_SETREDRAW, FALSE, 0);
    const LRESULT result = DefSubclassProc(hwnd, msg, wParam, lParam);
    edit_ime::AfterDefault(hwnd, msg);
    if (changes_visual) compositor.SynchronizeEditSelection(hwnd, msg, wParam, lParam);
    if (changes_visual && GetPropW(hwnd, L"Pulse.DialogNativeEditSnapshot")) compositor.PresentNativeEdit(hwnd);
    if (custom_paint) {
        if (suppress_native) SendMessageW(hwnd, WM_SETREDRAW, TRUE, 0);
        HideCaret(hwnd);
        // TranslateMessage queues WM_CHAR before dispatching a text key.
        MSG character{};
        if (msg == WM_KEYDOWN && PeekMessageW(&character, hwnd, WM_CHAR, WM_CHAR, PM_NOREMOVE))
            InvalidateRect(hwnd, nullptr, FALSE);
        else PresentEdit(compositor, hwnd, format, foreground, background);
    } else if (msg == WM_KILLFOCUS && compositor.UsesComposedEdits(hwnd) &&
        IsWindowVisible(hwnd) && CustomEdit(compositor, hwnd)) {
        PresentEdit(compositor, hwnd, format, foreground, background);
    }
    return result;
}

}
