// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "dialog_lifecycle.h"
#include "ui_compositor.h"
#include "../common/localization.h"
#include "lumatext_renderer.h"
#include "edit_composition.h"
#include "typography.h"
#include "FluentTokens.h"
#include <commctrl.h>
#include <prsht.h>
#include <shellscalingapi.h>
#include <shlobj.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace pulse::ui {

struct Compositor::DialogTitleLayout {
    ComPtr<IDWriteTextLayout> layout;
    ComPtr<IDWriteRenderingParams2> render_params;
    std::wstring text;
    float width = 0, height = 0;
    float baseline = 0;
    std::uint64_t generation = 0;
    bool natural_sharp = false;
};

Compositor::Compositor() = default;
Compositor::~Compositor() { Shutdown(); }

bool Compositor::CheckGraphics(HRESULT hr, const wchar_t* stage) {
    if (SUCCEEDED(hr)) return true;
    wchar_t message[256]{};
    swprintf_s(message, L"%s failed (HRESULT 0x%08X)", stage, static_cast<unsigned>(hr));
    initialization_error_ = message;
    PWSTR local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
        const std::wstring directory = std::wstring(local) + L"\\Pulse";
        CoTaskMemFree(local);
        CreateDirectoryW(directory.c_str(), nullptr);
        FILE* log = nullptr;
        if (_wfopen_s(&log, (directory + L"\\pulse_graphics.log").c_str(), L"a, ccs=UTF-8") == 0) {
            fwprintf(log, L"%s\n", message);
            fclose(log);
        }
    }
    return false;
}

bool Compositor::IsDeviceLost(HRESULT hr) {
    return hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED ||
           hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

bool Compositor::Init(HWND hwnd, bool software_device) {
    initialization_error_.clear();
    animation_frames_paused_ = true;
    hwnd_ = hwnd;
    software_device_ = software_device;
    device_lost_ = false;
    if (!InitD3D()) return false;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    width_ = std::max(1L, rc.right - rc.left);
    height_ = std::max(1L, rc.bottom - rc.top);
    if (!CreateSwapChain()) return false;
    if (transparentComposition_) {
        editComposition_ = std::make_unique<EditComposition>(hwnd_, compositionDevice_.get(),
            d2dDevice_.get(), opacityEffect_.get());
        if (!editComposition_->Available()) editComposition_.reset();
    }
    ResizeSwapChain();
    BindDialogComposition(hwnd_, compositionDevice_.get(), compositionVisual_.get(), opacityEffect_.get());
    return targetBitmap_.get() != nullptr;
}

void Compositor::Shutdown() {
    animation_frames_paused_ = true;
    DisableFrameLatencyWait();
    BindDialogComposition(hwnd_, nullptr, nullptr);
    if (!dc_.get() && !d3dDevice_.get()) return; // already shut down
    if (lumaText_) lumaText_->Shutdown();
    editComposition_.reset();
    dialog_title_layout_.reset();
    frame_copy_.reset();
    targetBitmap_.reset();
    if (dc_.get()) dc_->SetTarget(nullptr);
    if (compositionTarget_.get()) compositionTarget_->SetRoot(nullptr);
    if (compositionDevice_.get()) compositionDevice_->Commit();
    compositionVisual_.reset();
    opacityEffect_.reset();
    compositionTarget_.reset();
    compositionDevice_.reset();
    swapChain_.reset();
    swap_chain_flags_ = 0;
    dc_.reset();
    d2dDevice_.reset();
    d2dFactory_.reset();
    dxgiDevice_.reset();
    d3dDevice_.reset();
    dwriteFactory_.reset();
    textRenderingParams_.reset();
    text_params_monitor_ = nullptr;
    text_params_mode_ = -1;
    typography::InvalidateCaches();
    textFormat_.reset();
    fileNameFormat_.reset();
    smallFormat_.reset();
    headerFormat_.reset();
    dialogTitleFormat_.reset();
    tabFormat_.reset();
    addressFormat_.reset();
    iconFormat_.reset();
    transparentComposition_ = false;
    hwnd_ = nullptr;
    device_lost_ = false;
    show_transition_pending_ = false;
}

bool Compositor::InitD3D() {
    struct SharedGraphics {
        ComPtr<ID3D11Device> d3d;
        ComPtr<IDXGIDevice1> dxgi;
        ComPtr<ID2D1Factory1> factory;
        ComPtr<ID2D1Device> d2d;
    };
    // Windows on this UI thread share bitmap resource domains, while their
    // targets, text formats, DPI and LumaText renderers remain independent.
    static thread_local std::array<SharedGraphics, 2> devices;
    auto& shared = devices[software_device_];
    const auto retain = []<typename T>(ComPtr<T>& destination, T* source) {
        destination.reset();
        destination.p = source;
        if (source) source->AddRef();
    };
    HRESULT hr = S_OK;
    if (shared.d2d.get() && SUCCEEDED(shared.d3d->GetDeviceRemovedReason())) {
        retain(d3dDevice_, shared.d3d.get());
        retain(dxgiDevice_, shared.dxgi.get());
        retain(d2dFactory_, shared.factory.get());
        retain(d2dDevice_, shared.d2d.get());
    } else {
        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1 };
        if (!software_device_) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                &d3dDevice_, nullptr, nullptr);
        }
        if (software_device_ || FAILED(hr)) {
            hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                &d3dDevice_, nullptr, nullptr);
        }
        if (!CheckGraphics(hr, L"D3D11CreateDevice (hardware/WARP)")) return false;

        hr = d3dDevice_->QueryInterface(&dxgiDevice_);
        if (!CheckGraphics(hr, L"IDXGIDevice1")) return false;

        D2D1_FACTORY_OPTIONS opts{};
#ifdef _DEBUG
        opts.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
        hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
            &opts, reinterpret_cast<void**>(&d2dFactory_));
        if (!CheckGraphics(hr, L"D2D1CreateFactory")) return false;

        hr = d2dFactory_->CreateDevice(dxgiDevice_.get(), &d2dDevice_);
        if (!CheckGraphics(hr, L"D2D CreateDevice")) return false;
        retain(shared.d3d, d3dDevice_.get());
        retain(shared.dxgi, dxgiDevice_.get());
        retain(shared.factory, d2dFactory_.get());
        retain(shared.d2d, d2dDevice_.get());
    }

    hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc_);
    if (!CheckGraphics(hr, L"D2D CreateDeviceContext")) return false;

    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dc_->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory2),
        reinterpret_cast<IUnknown**>(&dwriteFactory_));
    if (!CheckGraphics(hr, L"DWriteCreateFactory")) return false;

    UpdateTextRenderingParams(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
    if (!lumaText_) lumaText_ = std::make_unique<LumaTextRenderer>();
    lumaText_->Init(dwriteFactory_.get(), dc_.get());

    return true;
}

bool Compositor::DrawLumaText(std::wstring_view text, IDWriteTextFormat* format,
                              const D2D1_RECT_F& bounds,
                              const D2D1_COLOR_F& foreground,
                              const D2D1_COLOR_F& background,
                              DWRITE_TEXT_ALIGNMENT alignment) {
    if (!typography::UsesLumaText(this, format)) return false;
    if (lumaText_->Draw(text, format, bounds, foreground, background, alignment)) {
        return true;
    }
    lumaText_->RecordFallback();
    return false;
}

bool Compositor::DrawDialogTitle(std::wstring_view text, const D2D1_RECT_F& bounds,
                                 const D2D1_COLOR_F& foreground) {
    if (!dc_.get() || !dialogTitleFormat_.get() || text.empty()) return false;
    const auto rect = D2D1::RectF(std::round(bounds.left), std::round(bounds.top),
        std::round(bounds.right), std::round(bounds.bottom));
    const float width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (width <= 0 || height <= 0) return false;
    const auto generation = typography::Generation();
    const bool natural_sharp = typography::CurrentTextRenderMode() == typography::TextRenderMode::Sharp &&
        !IsHighContrast();
    const auto* cached = dialog_title_layout_.get();
    if (!cached || cached->text != text || cached->width != width || cached->height != height ||
        cached->generation != generation || cached->natural_sharp != natural_sharp) {
        auto title = std::make_unique<DialogTitleLayout>();
        if (natural_sharp && textRenderingParams_.get()) {
            auto* const base = textRenderingParams_.get();
            // Keep Sharp body text intact; captions use the approved natural outline style.
            if (FAILED(dwriteFactory_->CreateCustomRenderingParams(
                base->GetGamma(), base->GetEnhancedContrast(), base->GetGrayscaleEnhancedContrast(),
                base->GetClearTypeLevel(), DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                DWRITE_GRID_FIT_MODE_DISABLED, &title->render_params))) title->render_params.reset();
        }
        const HRESULT result = title->render_params.get()
            ? dwriteFactory_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()),
                dialogTitleFormat_.get(), width, height, &title->layout)
            : typography::CreateTextLayout(dwriteFactory_.get(), text.data(),
                static_cast<UINT32>(text.size()), dialogTitleFormat_.get(), width, height, &title->layout);
        if (FAILED(result)) return false;
        title->layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TEXT_METRICS metrics{};
        DWRITE_LINE_METRICS line{};
        UINT32 count = 0;
        if (FAILED(title->layout->GetMetrics(&metrics)) ||
            FAILED(title->layout->GetLineMetrics(&line, 1, &count)) || count != 1) return false;
        title->baseline = metrics.top + line.baseline;
        title->text = text; title->width = width; title->height = height; title->generation = generation;
        title->natural_sharp = natural_sharp;
        dialog_title_layout_ = std::move(title);
    }
    const auto& title = *dialog_title_layout_;
    // Align the baseline, rather than resampling a completed text bitmap.
    const auto origin = D2D1::Point2F(rect.left,
        std::round(rect.top + title.baseline) - title.baseline);
    dc_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
    bool drawn = false;
    if (LumaTextEnabled()) {
        // Keep the bold face's designed weight without body-text dilation.
        drawn = lumaText_->DrawLayout(origin, title.layout.get(), foreground, false, false);
        if (!drawn) lumaText_->RecordFallback();
    }
    if (!drawn) {
        ComPtr<ID2D1SolidColorBrush> brush;
        if (SUCCEEDED(dc_->CreateSolidColorBrush(foreground, &brush))) {
            ComPtr<IDWriteRenderingParams> previous;
            if (title.render_params.get()) {
                dc_->GetTextRenderingParams(&previous);
                dc_->SetTextRenderingParams(title.render_params.get());
            }
            dc_->DrawTextLayout(origin, title.layout.get(), brush.get());
            if (title.render_params.get()) dc_->SetTextRenderingParams(previous.get());
            drawn = true;
        }
    }
    dc_->PopAxisAlignedClip();
    return drawn;
}

void Compositor::DrawTextLayout(D2D1_POINT_2F origin, IDWriteTextLayout* layout,
                                ID2D1SolidColorBrush* brush, D2D1_DRAW_TEXT_OPTIONS options) {
    if (!dc_.get() || !layout || !brush) return;
    // Colour fonts (emoji) keep DirectWrite's colour glyph path.
    if (!(options & D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT) && LumaTextEnabled()) {
        D2D1_COLOR_F color = brush->GetColor();
        color.a *= brush->GetOpacity();
        if (lumaText_->DrawLayout(origin, layout, color,
                                  (options & D2D1_DRAW_TEXT_OPTIONS_CLIP) != 0)) {
            return;
        }
        lumaText_->RecordFallback();
    }
    dc_->DrawTextLayout(origin, layout, brush, options);
}

bool Compositor::DrawLumaTextSplit(std::wstring_view text, IDWriteTextFormat* format,
                                   const D2D1_RECT_F& bounds,
                                   const D2D1_COLOR_F& foreground, std::uint32_t split,
                                   const D2D1_COLOR_F& split_foreground,
                                   const D2D1_COLOR_F& background) {
    if (!LumaTextEnabled()) return false;
    if (lumaText_->DrawSplit(text, format, bounds, foreground, split, split_foreground,
                             background)) {
        return true;
    }
    lumaText_->RecordFallback();
    return false;
}

bool Compositor::MeasureLumaText(std::wstring_view text, IDWriteTextFormat* format,
                                 float& width, float* height) {
    if (!typography::UsesLumaText(this, format)) return false;
    return lumaText_->Measure(text, format, width, height);
}

bool Compositor::PaintLumaEdit(HWND hwnd, HDC hdc, IDWriteTextFormat* format,
                               const D2D1_COLOR_F& foreground,
                               const D2D1_COLOR_F& background) {
    if (!CustomEditEnabled()) return false;
    return lumaText_->PaintEdit(hwnd, hdc, format, foreground, background);
}

bool Compositor::PresentLumaEdit(HWND hwnd, IDWriteTextFormat* format,
                                 const D2D1_COLOR_F& foreground,
                                 const D2D1_COLOR_F& background) {
    if (!hwnd) return false;
    if (UsesComposedEdits(hwnd)) {
        if (!CustomEditEnabled()) return false;
        ComPtr<ID2D1Bitmap1> pixels;
        const bool ok = lumaText_->PaintEditBitmap(hwnd, format, foreground, background, &pixels) &&
            editComposition_->Present(hwnd, pixels.get());
        ValidateRect(hwnd, nullptr);
        return ok;
    }
    // LWA_ALPHA children use Windows' redirected surface. Mixing that mode
    // with UpdateLayeredWindow fails; paint our bitmap into their DC instead.
    DWORD layered_flags = 0;
    const bool redirected = GetLayeredWindowAttributes(hwnd, nullptr, nullptr, &layered_flags) &&
        (layered_flags & LWA_ALPHA);
    HDC hdc = redirected ? GetDC(hwnd) : nullptr;
    const bool ok = (!redirected || hdc) && PaintLumaEdit(hwnd, hdc, format, foreground, background);
    if (hdc) ReleaseDC(hwnd, hdc);
    ValidateRect(hwnd, nullptr);
    return ok;
}

bool Compositor::UsesComposedEdits(HWND edit) const {
    return editComposition_ && GetParent(edit) == hwnd_;
}
bool Compositor::PresentNativeEdit(HWND edit) {
    // Native HWND pixels join the shared visual while the complete dialog fades.
    if (!UsesComposedEdits(edit)) return false;
    RECT rect{}; GetClientRect(edit, &rect);
    if (rect.right <= 0 || rect.bottom <= 0) return false;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = rect.right; info.bmiHeader.biHeight = -rect.bottom;
    info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
    HDC memory = CreateCompatibleDC(nullptr);
    void* pixels = nullptr;
    HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    bool presented = false;
    if (memory && bitmap) {
        const auto old = SelectObject(memory, bitmap);
        SendMessageW(edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory), PRF_CLIENT | PRF_ERASEBKGND);
        GdiFlush();
        auto* bytes = static_cast<BYTE*>(pixels);
        for (size_t offset = 3; offset < static_cast<size_t>(rect.right) * rect.bottom * 4; offset += 4)
            bytes[offset] = 255;
        ComPtr<ID2D1Bitmap1> image;
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(dc_->CreateBitmap(D2D1::SizeU(rect.right, rect.bottom), pixels, rect.right * 4, props, &image)))
            presented = editComposition_->Present(edit, image.get(), true);
        SelectObject(memory, old);
    }
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    return presented;
}
void Compositor::SynchronizeEditSurface(HWND edit) {
    if (editComposition_) editComposition_->Synchronize(edit);
}
void Compositor::SetEditOpacity(HWND edit, float opacity) {
    if (!edit || !IsWindow(edit)) return;
    const BYTE alpha = static_cast<BYTE>(std::lround(std::clamp(opacity, 0.0f, 1.0f) * 255.0f));
    if (alpha == 255) RemovePropW(edit, L"Pulse.EditOpacity");
    else SetPropW(edit, L"Pulse.EditOpacity", reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(alpha) + 1));
    SetLayeredWindowAttributes(edit, 0, DialogChildOpacity(edit, alpha), LWA_ALPHA);
    SynchronizeEditSurface(edit);
}
void Compositor::RemoveEditSurface(HWND edit) {
    if (editComposition_) editComposition_->Remove(edit);
}

LRESULT Compositor::CallLumaEditMouse(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                      IDWriteTextFormat* format) {
    if (CustomEditEnabled())
        return lumaText_->CallEditDefaultMouse(hwnd, msg, wParam, lParam, format);
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

bool Compositor::LumaTextAvailable() const noexcept {
    return lumaText_ && lumaText_->Enabled();
}

void Compositor::SynchronizeEditSelection(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (lumaText_) lumaText_->SynchronizeEditSelection(hwnd, msg, wParam, lParam);
}

bool Compositor::LumaTextEnabled() const noexcept {
    return LumaTextAvailable() && typography::UseLumaTextForUi() && !IsHighContrast();
}

bool Compositor::CustomEditEnabled() const noexcept {
    return LumaTextAvailable() && !IsHighContrast();
}

const LumaTextStats* Compositor::GetLumaTextStats() const noexcept {
    return lumaText_ ? &lumaText_->Stats() : nullptr;
}

bool Compositor::CreateSwapChain() {
    ComPtr<IDXGIAdapter> adapter;
    if (!CheckGraphics(dxgiDevice_->GetAdapter(&adapter), L"DXGI GetAdapter")) return false;
    ComPtr<IDXGIFactory2> factory;
    if (!CheckGraphics(adapter->GetParent(IID_PPV_ARGS(&factory)), L"IDXGIFactory2")) return false;

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = static_cast<UINT>(std::max(1, width_));
    desc.Height = static_cast<UINT>(std::max(1, height_));
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    wchar_t pacing[16]{};
    if (GetEnvironmentVariableW(L"PULSE_FRAME_PACING", pacing, ARRAYSIZE(pacing)) == 8 &&
        wcscmp(pacing, L"waitable") == 0)
        desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

    HRESULT hr = DCompositionCreateDevice(dxgiDevice_.get(), __uuidof(IDCompositionDevice),
        reinterpret_cast<void**>(&compositionDevice_));
    if (SUCCEEDED(hr)) {
        hr = factory->CreateSwapChainForComposition(
            d3dDevice_.get(), &desc, nullptr, &swapChain_);
        if (FAILED(hr) && desc.SwapEffect == DXGI_SWAP_EFFECT_FLIP_DISCARD) {
            swapChain_.reset();
            desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            hr = factory->CreateSwapChainForComposition(d3dDevice_.get(), &desc, nullptr, &swapChain_);
        }
        if (FAILED(hr) && desc.Flags) {
            swapChain_.reset();
            desc.Flags = 0;
            hr = factory->CreateSwapChainForComposition(d3dDevice_.get(), &desc, nullptr, &swapChain_);
        }
    }
    if (SUCCEEDED(hr)) hr = compositionDevice_->CreateTargetForHwnd(hwnd_, FALSE, &compositionTarget_);
    if (SUCCEEDED(hr)) hr = compositionDevice_->CreateVisual(&compositionVisual_);
    if (SUCCEEDED(hr)) hr = compositionDevice_->CreateEffectGroup(&opacityEffect_);
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetEffect(opacityEffect_.get());
    if (SUCCEEDED(hr)) hr = compositionVisual_->SetContent(swapChain_.get());
    if (SUCCEEDED(hr)) hr = compositionTarget_->SetRoot(compositionVisual_.get());
    if (SUCCEEDED(hr)) hr = compositionDevice_->Commit();

    if (SUCCEEDED(hr)) {
        transparentComposition_ = true;
    } else {
        compositionVisual_.reset();
        opacityEffect_.reset();
        compositionTarget_.reset();
        compositionDevice_.reset();
        swapChain_.reset();
        desc.Scaling = DXGI_SCALING_STRETCH;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        hr = factory->CreateSwapChainForHwnd(d3dDevice_.get(), hwnd_, &desc,
            nullptr, nullptr, &swapChain_);
        if (FAILED(hr) && desc.Flags) {
            swapChain_.reset();
            desc.Flags = 0;
            hr = factory->CreateSwapChainForHwnd(d3dDevice_.get(), hwnd_, &desc,
                nullptr, nullptr, &swapChain_);
        }
        if (!CheckGraphics(hr, L"CreateSwapChainForHwnd")) return false;
    }

    swap_chain_flags_ = desc.Flags;
    if (swap_chain_flags_ & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
        wchar_t latency[4]{};
        const UINT requested_latency = GetEnvironmentVariableW(L"PULSE_FRAME_LATENCY", latency, ARRAYSIZE(latency)) == 1 &&
            latency[0] == L'2' ? 2 : 1;
        UINT actual_latency = 0;
        ComPtr<IDXGISwapChain2> chain;
        if (SUCCEEDED(swapChain_->QueryInterface(&chain))) {
            if (SUCCEEDED(chain->SetMaximumFrameLatency(requested_latency)) &&
                SUCCEEDED(chain->GetMaximumFrameLatency(&actual_latency)) && actual_latency == requested_latency)
                frame_latency_waitable_ = chain->GetFrameLatencyWaitableObject();
            if (!frame_latency_waitable_) chain->SetMaximumFrameLatency(1);
        }
    }
    if (!frame_latency_waitable_) {
        dxgiDevice_->SetMaximumFrameLatency(1);
    }
    return true;
}

void Compositor::DisableFrameLatencyWait() {
    if (frame_latency_waitable_) {
        CloseHandle(frame_latency_waitable_);
        ComPtr<IDXGISwapChain2> chain;
        if (swapChain_.get() && SUCCEEDED(swapChain_->QueryInterface(&chain)))
            chain->SetMaximumFrameLatency(1);
        if (dxgiDevice_.get()) dxgiDevice_->SetMaximumFrameLatency(1);
    }
    frame_latency_waitable_ = nullptr;
}

PresentationStatistics Compositor::ReadPresentationStatistics() const {
    PresentationStatistics result;
    if (!swapChain_.get()) return result;
    result.last_present_result = swapChain_->GetLastPresentCount(&result.last_present_count);
    result.frame_result = swapChain_->GetFrameStatistics(&result.frame);
    result.description_result = swapChain_->GetDesc1(&result.description);
    ComPtr<IDXGISwapChainMedia> media;
    result.media_interface_result = swapChain_->QueryInterface(&media);
    result.media_result = result.media_interface_result;
    if (SUCCEEDED(result.media_interface_result))
        result.media_result = media->GetFrameStatisticsMedia(&result.media);
    return result;
}

void Compositor::ResizeSwapChain() {
    animation_frames_paused_ = true;
    if (!swapChain_.get() || width_ <= 0 || height_ <= 0) return;
    frame_copy_.reset();
    targetBitmap_.reset();
    dc_->SetTarget(nullptr);
    HRESULT hr = swapChain_->ResizeBuffers(0, (UINT)width_, (UINT)height_,
        DXGI_FORMAT_UNKNOWN, swap_chain_flags_);
    if (FAILED(hr)) {
        CheckGraphics(hr, L"ResizeBuffers");
        if (IsDeviceLost(hr)) NotifyDeviceLost(hr);
        return;
    }

    ComPtr<IDXGISurface> surface;
    hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&surface));
    if (FAILED(hr)) {
        CheckGraphics(hr, L"SwapChain GetBuffer");
        if (IsDeviceLost(hr)) NotifyDeviceLost(hr);
        return;
    }
    // Layout, hit-testing, and text formats already apply the window scale.
    // Keep the D2D target at 96 DPI so per-monitor scaling happens exactly once.
    // Using the monitor DPI here as well produced scale^2 sizing and clipped
    // off-screen flyout text on 125/150/200% displays.
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
            transparentComposition_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE),
        96.0f, 96.0f);
    hr = dc_->CreateBitmapFromDxgiSurface(surface.get(), &props, &targetBitmap_);
    if (FAILED(hr)) {
        CheckGraphics(hr, L"CreateBitmapFromDxgiSurface");
        if (IsDeviceLost(hr)) NotifyDeviceLost(hr);
        return;
    }
    dc_->SetTarget(targetBitmap_.get());
    animation_frames_paused_ = false;
}

void Compositor::Resize(int width, int height) {
    if (width == width_ && height == height_ && targetBitmap_.get()) return;
    width_ = width;
    height_ = height;
    if (swapChain_.get()) ResizeSwapChain();
}

void Compositor::QueueShowTransition() {
    if (!opacityEffect_.get() || !compositionDevice_.get()) return;
    BOOL animations = TRUE;
    if (!SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animations, 0) || !animations) {
        opacityEffect_->SetOpacity(1.0f);
        compositionDevice_->Commit();
        return;
    }
    HIGHCONTRASTW contrast{sizeof(contrast)};
    if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) &&
        (contrast.dwFlags & HCF_HIGHCONTRASTON)) {
        opacityEffect_->SetOpacity(1.0f);
        compositionDevice_->Commit();
        return;
    }
    // The window can become visible before its first paint. Keep the composed
    // layer transparent until Present starts the animation from a full frame.
    show_transition_pending_ = true;
    opacityEffect_->SetOpacity(0.0f);
    compositionDevice_->Commit();
}

bool Compositor::UpdateTextRenderingParams(HMONITOR monitor) {
    if (!dwriteFactory_.get() || !dc_.get()) return false;
    if (!monitor && hwnd_) monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    const int mode = static_cast<int>(typography::CurrentTextRenderMode());
    if (textRenderingParams_.get() && monitor == text_params_monitor_ && mode == text_params_mode_) return true;

    ComPtr<IDWriteRenderingParams2> next;
    if (FAILED(typography::CreateRenderingParams(dwriteFactory_.get(), monitor, &next)) ||
        !next.get()) {
        return false;
    }
    const bool monitor_changed = text_params_monitor_ && text_params_monitor_ != monitor;
    textRenderingParams_ = std::move(next);
    dialog_title_layout_.reset();
    text_params_monitor_ = monitor;
    text_params_mode_ = mode;
    dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    dc_->SetTextRenderingParams(textRenderingParams_.get());
    if (monitor_changed && hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}

bool Compositor::CaptureFrame() {
    if (!dc_.get() || !targetBitmap_.get()) return false;
    const auto size = targetBitmap_->GetPixelSize();
    if (!frame_copy_.get() || frame_copy_->GetPixelSize() != size) {
        frame_copy_.reset();
        const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
            targetBitmap_->GetPixelFormat(), 96.0f, 96.0f);
        if (FAILED(dc_->CreateBitmap(size, nullptr, 0, props, &frame_copy_))) return false;
    }
    if (FAILED(frame_copy_->CopyFromBitmap(nullptr, targetBitmap_.get(), nullptr))) {
        frame_copy_.reset();
        return false;
    }
    return true;
}

bool Compositor::Present() {
    animation_frames_paused_ = true;
    if (device_lost_ || !swapChain_.get()) return false;
    if (hwnd_) UpdateTextRenderingParams(
        MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
    HRESULT hr = swapChain_->Present(1, 0);
    if (FAILED(hr)) {
        if (IsDeviceLost(hr)) NotifyDeviceLost(hr);
        return false;
    }
    // OCCLUDED is a success status, but does not pace the animation loop.
    const bool presented = hr == S_OK;
    const bool occluded = hr == DXGI_STATUS_OCCLUDED;
    if (compositionDevice_.get()) {
        if (show_transition_pending_ && opacityEffect_.get()) {
            show_transition_pending_ = false;
            constexpr double duration = 0.18;
            ComPtr<IDCompositionAnimation> fade;
            if (SUCCEEDED(compositionDevice_->CreateAnimation(&fade))) {
                // Smoothstep keeps the first half of the fade visible; a cubic
                // ease-out reaches near-opaque before the eye can register it.
                fade->AddCubic(0.0, 0.0f, 0.0f,
                    static_cast<float>(3.0 / (duration * duration)),
                    static_cast<float>(-2.0 / (duration * duration * duration)));
                fade->AddCubic(duration, 1.0f, 0.0f, 0.0f, 0.0f);
                fade->End(duration, 1.0f);
                if (FAILED(opacityEffect_->SetOpacity(fade.get())))
                    opacityEffect_->SetOpacity(1.0f);
            } else {
                opacityEffect_->SetOpacity(1.0f);
            }
        }
        hr = compositionDevice_->Commit();
        if (FAILED(hr) && IsDeviceLost(hr)) NotifyDeviceLost(hr);
    }
    animation_frames_paused_ = !presented || FAILED(hr);
    return (presented || occluded) && SUCCEEDED(hr);
}

void Compositor::NotifyDeviceLost(HRESULT) {
    if (device_lost_) return;
    device_lost_ = true;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

bool Compositor::Recover() {
    if (!device_lost_) return true;
    const HWND hwnd = hwnd_;
    if (!hwnd) return false;
    Shutdown();
    if (!Init(hwnd, software_device_)) {
        device_lost_ = true;
        return false;
    }
    return true;
}

bool Compositor::SaveSnapshot(const wchar_t* path) {
    if (!swapChain_.get() || !d3dDevice_.get()) return false;

    ComPtr<ID3D11Texture2D> backBuffer;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) return false;

    D3D11_TEXTURE2D_DESC desc{};
    backBuffer->GetDesc(&desc);

    ComPtr<ID3D11DeviceContext> ctx;
    d3dDevice_->GetImmediateContext(&ctx);

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    hr = d3dDevice_->CreateTexture2D(&desc, nullptr, &staging);
    if (FAILED(hr)) return false;

    ctx->CopyResource(staging.get(), backBuffer.get());

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) return false;

    ComPtr<IWICImagingFactory> wic;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&wic));
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    ComPtr<IWICStream> stream;
    hr = wic->CreateStream(&stream);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }
    hr = stream->InitializeFromFilename(path, GENERIC_WRITE);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    ComPtr<IWICBitmapEncoder> encoder;
    hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }
    hr = encoder->Initialize(stream.get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }
    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    hr = frame->SetSize(desc.Width, desc.Height);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&format);
    if (FAILED(hr)) { ctx->Unmap(staging.get(), 0); return false; }

    // Composition surfaces are premultiplied; PNG stores straight-alpha colors.
    ComPtr<IWICBitmap> pixels;
    hr = wic->CreateBitmapFromMemory(desc.Width, desc.Height, GUID_WICPixelFormat32bppPBGRA,
        mapped.RowPitch, mapped.RowPitch * desc.Height, static_cast<BYTE*>(mapped.pData), &pixels);
    ComPtr<IWICFormatConverter> straight;
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&straight);
    if (SUCCEEDED(hr)) hr = straight->Initialize(pixels.get(), GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(straight.get(), nullptr);
    ctx->Unmap(staging.get(), 0);
    if (FAILED(hr)) return false;

    hr = frame->Commit();
    if (FAILED(hr)) return false;
    hr = encoder->Commit();
    return SUCCEEDED(hr);
}

static void CreateFormat(IDWriteFactory2* factory, float size, DWRITE_FONT_WEIGHT weight,
                         typography::FontRole role, ComPtr<IDWriteTextFormat>& fmt) {
    if (!factory) return;
    typography::CreateTextFormat(factory, {role, size, weight}, &fmt);
    if (fmt.get()) {
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        fmt->SetTrimming(&trimming, nullptr);
    }
}

void Compositor::RecreateTextFormats(float scale) {
    typography::ClearMeasurementCache();
    UpdateTextRenderingParams(hwnd_
        ? MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) : nullptr);
    textFormat_.reset();
    fileNameFormat_.reset();
    smallFormat_.reset();
    headerFormat_.reset();
    dialog_title_layout_.reset();
    dialogTitleFormat_.reset();
    tabFormat_.reset();
    addressFormat_.reset();
    iconFormat_.reset();
    CreateFormat(dwriteFactory_.get(), 14.0f * scale, DWRITE_FONT_WEIGHT_NORMAL,
        typography::FontRole::Text, textFormat_);
    if (textFormat_.get()) textFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    CreateFormat(dwriteFactory_.get(), 14.0f * scale, DWRITE_FONT_WEIGHT_NORMAL,
        typography::FontRole::Text, fileNameFormat_);
    if (fileNameFormat_.get()) fileNameFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    CreateFormat(dwriteFactory_.get(), 12.0f * scale, DWRITE_FONT_WEIGHT_NORMAL,
        typography::FontRole::Text, smallFormat_);
    if (smallFormat_.get()) smallFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    CreateFormat(dwriteFactory_.get(), 14.0f * scale, DWRITE_FONT_WEIGHT_SEMI_BOLD,
        typography::FontRole::Display, headerFormat_);
    const auto title = typography::kDialogTitle;
    // Match the whole-pixel font height of the native new-item/archive captions.
    CreateFormat(dwriteFactory_.get(), static_cast<float>(typography::EditFontPixels(scale, title.size)),
        title.weight, title.role, dialogTitleFormat_);
    if (dialogTitleFormat_.get()) {
        dialogTitleFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(dwriteFactory_->CreateEllipsisTrimmingSign(dialogTitleFormat_.get(), &ellipsis))) {
            const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            dialogTitleFormat_->SetTrimming(&trim, ellipsis.get());
        }
    }
    CreateFormat(dwriteFactory_.get(), 13.0f * scale, DWRITE_FONT_WEIGHT_NORMAL,
        typography::FontRole::Text, tabFormat_);
    if (tabFormat_.get()) {
        tabFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        tabFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    CreateFormat(dwriteFactory_.get(), 14.0f * scale, DWRITE_FONT_WEIGHT_NORMAL,
        typography::FontRole::Text, addressFormat_);

    // Icon font for Fluent glyphs.
    typography::CreateTextFormat(dwriteFactory_.get(),
        {typography::FontRole::Icon, 16.0f * scale}, &iconFormat_);
    if (iconFormat_.get()) {
        iconFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        iconFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
}

} // namespace pulse::ui
