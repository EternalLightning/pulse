// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include <d2d1.h>
#include <wrl/implements.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <vector>

namespace pulse::ui {

// D2D can pass the initial A8 bytes straight to the driver. Some drivers read
// whole four-byte words from each row, so the last row also needs padding.
inline HRESULT AlignLumaTextMaskRows(const void* pixels, D2D1_SIZE_U size,
                                    UINT32& pitch, std::vector<uint8_t>& rows) {
    if (!pixels || !size.width || !size.height || pitch < size.width || !(pitch & 3u))
        return S_FALSE;
    if (pitch > (std::numeric_limits<UINT32>::max)() - 3u)
        return E_INVALIDARG;
    const UINT32 aligned_pitch = (pitch + 3u) & ~3u;
    if (size.height > rows.max_size() / aligned_pitch)
        return E_OUTOFMEMORY;
    try {
        rows.resize(static_cast<size_t>(aligned_pitch) * size.height);
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    const auto* src = static_cast<const uint8_t*>(pixels);
    for (UINT32 y = 0; y < size.height; ++y) {
        auto* dst = rows.data() + static_cast<size_t>(y) * aligned_pitch;
        std::memcpy(dst, src + static_cast<size_t>(y) * pitch, size.width);
        std::memset(dst + size.width, 0, aligned_pitch - size.width);
    }
    pitch = aligned_pitch;
    return S_OK;
}

// LumaText's renderer accepts ID2D1RenderTarget. Forward its drawing to the
// same device and normalize only initial A8 mask uploads from the pinned SDK.
class LumaTextMaskTarget final : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    Microsoft::WRL::ChainInterfaces<ID2D1RenderTarget, ID2D1Resource>> {
public:
    explicit LumaTextMaskTarget(ID2D1RenderTarget* target) : target_(target) {}

    HRESULT STDMETHODCALLTYPE CreateBitmap(D2D1_SIZE_U size, const void* pixels, UINT32 pitch,
        const D2D1_BITMAP_PROPERTIES* properties, ID2D1Bitmap** bitmap) override {
        if (properties && properties->pixelFormat.format == DXGI_FORMAT_A8_UNORM) {
            const HRESULT hr = AlignLumaTextMaskRows(pixels, size, pitch, rows_);
            if (FAILED(hr)) {
                if (bitmap) *bitmap = nullptr;
                return hr;
            }
            if (hr == S_OK) pixels = rows_.data();
        }
        return target_->CreateBitmap(size, pixels, pitch, properties, bitmap);
    }

    void STDMETHODCALLTYPE GetFactory(ID2D1Factory** factory) const override {
        target_->GetFactory(factory);
    }

    HRESULT STDMETHODCALLTYPE CreateBitmapFromWicBitmap(
        IWICBitmapSource* wicBitmapSource, const D2D1_BITMAP_PROPERTIES* bitmapProperties,
        ID2D1Bitmap** bitmap) override {
        return target_->CreateBitmapFromWicBitmap(wicBitmapSource, bitmapProperties, bitmap);
    }
    HRESULT STDMETHODCALLTYPE CreateSharedBitmap(
        REFIID riid, void* data, const D2D1_BITMAP_PROPERTIES* bitmapProperties,
        ID2D1Bitmap** bitmap) override {
        return target_->CreateSharedBitmap(riid, data, bitmapProperties, bitmap);
    }
    HRESULT STDMETHODCALLTYPE CreateBitmapBrush(
        ID2D1Bitmap* bitmap, const D2D1_BITMAP_BRUSH_PROPERTIES* bitmapBrushProperties,
        const D2D1_BRUSH_PROPERTIES* brushProperties, ID2D1BitmapBrush** bitmapBrush) override {
        return target_->CreateBitmapBrush(bitmap, bitmapBrushProperties, brushProperties, bitmapBrush);
    }
    HRESULT STDMETHODCALLTYPE CreateSolidColorBrush(
        const D2D1_COLOR_F* color, const D2D1_BRUSH_PROPERTIES* brushProperties,
        ID2D1SolidColorBrush** solidColorBrush) override {
        return target_->CreateSolidColorBrush(color, brushProperties, solidColorBrush);
    }
    HRESULT STDMETHODCALLTYPE CreateGradientStopCollection(
        const D2D1_GRADIENT_STOP* gradientStops, UINT32 gradientStopsCount,
        D2D1_GAMMA colorInterpolationGamma, D2D1_EXTEND_MODE extendMode,
        ID2D1GradientStopCollection** gradientStopCollection) override {
        return target_->CreateGradientStopCollection(gradientStops, gradientStopsCount,
            colorInterpolationGamma, extendMode, gradientStopCollection);
    }
    HRESULT STDMETHODCALLTYPE CreateLinearGradientBrush(
        const D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES* linearGradientBrushProperties,
        const D2D1_BRUSH_PROPERTIES* brushProperties, ID2D1GradientStopCollection* gradientStopCollection,
        ID2D1LinearGradientBrush** linearGradientBrush) override {
        return target_->CreateLinearGradientBrush(linearGradientBrushProperties, brushProperties,
            gradientStopCollection, linearGradientBrush);
    }
    HRESULT STDMETHODCALLTYPE CreateRadialGradientBrush(
        const D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES* radialGradientBrushProperties,
        const D2D1_BRUSH_PROPERTIES* brushProperties, ID2D1GradientStopCollection* gradientStopCollection,
        ID2D1RadialGradientBrush** radialGradientBrush) override {
        return target_->CreateRadialGradientBrush(radialGradientBrushProperties, brushProperties,
            gradientStopCollection, radialGradientBrush);
    }
    HRESULT STDMETHODCALLTYPE CreateCompatibleRenderTarget(
        const D2D1_SIZE_F* desiredSize, const D2D1_SIZE_U* desiredPixelSize,
        const D2D1_PIXEL_FORMAT* desiredFormat, D2D1_COMPATIBLE_RENDER_TARGET_OPTIONS options,
        ID2D1BitmapRenderTarget** bitmapRenderTarget) override {
        return target_->CreateCompatibleRenderTarget(desiredSize, desiredPixelSize, desiredFormat,
            options, bitmapRenderTarget);
    }
    HRESULT STDMETHODCALLTYPE CreateLayer(const D2D1_SIZE_F* size, ID2D1Layer** layer) override {
        return target_->CreateLayer(size, layer);
    }
    HRESULT STDMETHODCALLTYPE CreateMesh(ID2D1Mesh** mesh) override {
        return target_->CreateMesh(mesh);
    }
    void STDMETHODCALLTYPE DrawLine(
        D2D1_POINT_2F point0, D2D1_POINT_2F point1, ID2D1Brush* brush, FLOAT strokeWidth,
        ID2D1StrokeStyle* strokeStyle) override {
        target_->DrawLine(point0, point1, brush, strokeWidth, strokeStyle);
    }
    void STDMETHODCALLTYPE DrawRectangle(
        const D2D1_RECT_F* rect, ID2D1Brush* brush, FLOAT strokeWidth,
        ID2D1StrokeStyle* strokeStyle) override {
        target_->DrawRectangle(rect, brush, strokeWidth, strokeStyle);
    }
    void STDMETHODCALLTYPE FillRectangle(const D2D1_RECT_F* rect, ID2D1Brush* brush) override {
        target_->FillRectangle(rect, brush);
    }
    void STDMETHODCALLTYPE DrawRoundedRectangle(
        const D2D1_ROUNDED_RECT* roundedRect, ID2D1Brush* brush, FLOAT strokeWidth,
        ID2D1StrokeStyle* strokeStyle) override {
        target_->DrawRoundedRectangle(roundedRect, brush, strokeWidth, strokeStyle);
    }
    void STDMETHODCALLTYPE FillRoundedRectangle(
        const D2D1_ROUNDED_RECT* roundedRect, ID2D1Brush* brush) override {
        target_->FillRoundedRectangle(roundedRect, brush);
    }
    void STDMETHODCALLTYPE DrawEllipse(
        const D2D1_ELLIPSE* ellipse, ID2D1Brush* brush, FLOAT strokeWidth,
        ID2D1StrokeStyle* strokeStyle) override {
        target_->DrawEllipse(ellipse, brush, strokeWidth, strokeStyle);
    }
    void STDMETHODCALLTYPE FillEllipse(const D2D1_ELLIPSE* ellipse, ID2D1Brush* brush) override {
        target_->FillEllipse(ellipse, brush);
    }
    void STDMETHODCALLTYPE DrawGeometry(
        ID2D1Geometry* geometry, ID2D1Brush* brush, FLOAT strokeWidth,
        ID2D1StrokeStyle* strokeStyle) override {
        target_->DrawGeometry(geometry, brush, strokeWidth, strokeStyle);
    }
    void STDMETHODCALLTYPE FillGeometry(
        ID2D1Geometry* geometry, ID2D1Brush* brush, ID2D1Brush* opacityBrush) override {
        target_->FillGeometry(geometry, brush, opacityBrush);
    }
    void STDMETHODCALLTYPE FillMesh(ID2D1Mesh* mesh, ID2D1Brush* brush) override {
        target_->FillMesh(mesh, brush);
    }
    void STDMETHODCALLTYPE FillOpacityMask(
        ID2D1Bitmap* opacityMask, ID2D1Brush* brush, D2D1_OPACITY_MASK_CONTENT content,
        const D2D1_RECT_F* destinationRectangle, const D2D1_RECT_F* sourceRectangle) override {
        target_->FillOpacityMask(opacityMask, brush, content, destinationRectangle, sourceRectangle);
    }
    void STDMETHODCALLTYPE DrawBitmap(
        ID2D1Bitmap* bitmap, const D2D1_RECT_F* destinationRectangle, FLOAT opacity,
        D2D1_BITMAP_INTERPOLATION_MODE interpolationMode, const D2D1_RECT_F* sourceRectangle) override {
        target_->DrawBitmap(bitmap, destinationRectangle, opacity, interpolationMode, sourceRectangle);
    }
    void STDMETHODCALLTYPE DrawText(
        const WCHAR* string, UINT32 stringLength, IDWriteTextFormat* textFormat,
        const D2D1_RECT_F* layoutRect, ID2D1Brush* defaultFillBrush, D2D1_DRAW_TEXT_OPTIONS options,
        DWRITE_MEASURING_MODE measuringMode) override {
        target_->DrawText(string, stringLength, textFormat, layoutRect, defaultFillBrush, options,
            measuringMode);
    }
    void STDMETHODCALLTYPE DrawTextLayout(
        D2D1_POINT_2F origin, IDWriteTextLayout* textLayout, ID2D1Brush* defaultFillBrush,
        D2D1_DRAW_TEXT_OPTIONS options) override {
        target_->DrawTextLayout(origin, textLayout, defaultFillBrush, options);
    }
    void STDMETHODCALLTYPE DrawGlyphRun(
        D2D1_POINT_2F baselineOrigin, const DWRITE_GLYPH_RUN* glyphRun, ID2D1Brush* foregroundBrush,
        DWRITE_MEASURING_MODE measuringMode) override {
        target_->DrawGlyphRun(baselineOrigin, glyphRun, foregroundBrush, measuringMode);
    }
    void STDMETHODCALLTYPE SetTransform(const D2D1_MATRIX_3X2_F* transform) override {
        target_->SetTransform(transform);
    }
    void STDMETHODCALLTYPE GetTransform(D2D1_MATRIX_3X2_F* transform) const override {
        target_->GetTransform(transform);
    }
    void STDMETHODCALLTYPE SetAntialiasMode(D2D1_ANTIALIAS_MODE antialiasMode) override {
        target_->SetAntialiasMode(antialiasMode);
    }
    D2D1_ANTIALIAS_MODE STDMETHODCALLTYPE GetAntialiasMode() const override {
        return target_->GetAntialiasMode();
    }
    void STDMETHODCALLTYPE SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE textAntialiasMode) override {
        target_->SetTextAntialiasMode(textAntialiasMode);
    }
    D2D1_TEXT_ANTIALIAS_MODE STDMETHODCALLTYPE GetTextAntialiasMode() const override {
        return target_->GetTextAntialiasMode();
    }
    void STDMETHODCALLTYPE SetTextRenderingParams(IDWriteRenderingParams* textRenderingParams) override {
        target_->SetTextRenderingParams(textRenderingParams);
    }
    void STDMETHODCALLTYPE GetTextRenderingParams(IDWriteRenderingParams** textRenderingParams) const
        override {
        target_->GetTextRenderingParams(textRenderingParams);
    }
    void STDMETHODCALLTYPE SetTags(D2D1_TAG tag1, D2D1_TAG tag2) override {
        target_->SetTags(tag1, tag2);
    }
    void STDMETHODCALLTYPE GetTags(D2D1_TAG* tag1, D2D1_TAG* tag2) const override {
        target_->GetTags(tag1, tag2);
    }
    void STDMETHODCALLTYPE PushLayer(
        const D2D1_LAYER_PARAMETERS* layerParameters, ID2D1Layer* layer) override {
        target_->PushLayer(layerParameters, layer);
    }
    void STDMETHODCALLTYPE PopLayer() override {
        target_->PopLayer();
    }
    HRESULT STDMETHODCALLTYPE Flush(D2D1_TAG* tag1, D2D1_TAG* tag2) override {
        return target_->Flush(tag1, tag2);
    }
    void STDMETHODCALLTYPE SaveDrawingState(ID2D1DrawingStateBlock* drawingStateBlock) const override {
        target_->SaveDrawingState(drawingStateBlock);
    }
    void STDMETHODCALLTYPE RestoreDrawingState(ID2D1DrawingStateBlock* drawingStateBlock) override {
        target_->RestoreDrawingState(drawingStateBlock);
    }
    void STDMETHODCALLTYPE PushAxisAlignedClip(
        const D2D1_RECT_F* clipRect, D2D1_ANTIALIAS_MODE antialiasMode) override {
        target_->PushAxisAlignedClip(clipRect, antialiasMode);
    }
    void STDMETHODCALLTYPE PopAxisAlignedClip() override {
        target_->PopAxisAlignedClip();
    }
    void STDMETHODCALLTYPE Clear(const D2D1_COLOR_F* clearColor) override {
        target_->Clear(clearColor);
    }
    void STDMETHODCALLTYPE BeginDraw() override {
        target_->BeginDraw();
    }
    HRESULT STDMETHODCALLTYPE EndDraw(D2D1_TAG* tag1, D2D1_TAG* tag2) override {
        return target_->EndDraw(tag1, tag2);
    }
    D2D1_PIXEL_FORMAT STDMETHODCALLTYPE GetPixelFormat() const override {
        return target_->GetPixelFormat();
    }
    void STDMETHODCALLTYPE SetDpi(FLOAT dpiX, FLOAT dpiY) override {
        target_->SetDpi(dpiX, dpiY);
    }
    void STDMETHODCALLTYPE GetDpi(FLOAT* dpiX, FLOAT* dpiY) const override {
        target_->GetDpi(dpiX, dpiY);
    }
    D2D1_SIZE_F STDMETHODCALLTYPE GetSize() const override {
        return target_->GetSize();
    }
    D2D1_SIZE_U STDMETHODCALLTYPE GetPixelSize() const override {
        return target_->GetPixelSize();
    }
    UINT32 STDMETHODCALLTYPE GetMaximumBitmapSize() const override {
        return target_->GetMaximumBitmapSize();
    }
    BOOL STDMETHODCALLTYPE IsSupported(const D2D1_RENDER_TARGET_PROPERTIES* renderTargetProperties) const
        override {
        return target_->IsSupported(renderTargetProperties);
    }

private:
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
    std::vector<uint8_t> rows_;
};

} // namespace pulse::ui
