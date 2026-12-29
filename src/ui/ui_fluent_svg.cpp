// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// Unified command geometry, with the existing SVG loader retained for artwork.
#include "ui_renderer.h"
#include "fluent_svg_cache.h"
#include "command_icons.h"
#include "../common/resource_ids.h"
#include <d2d1svg.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace pulse::ui {
namespace {

command_icons::Icon CommandIconForResource(int resource_id) noexcept {
    using I = command_icons::Icon;
    switch (resource_id) {
    case IDR_FLUENT_COPY_SVG: return I::Copy;
    case IDR_FLUENT_STAR_SVG: return I::Star;
    case IDR_FLUENT_HISTORY_SVG: return I::History;
    case IDR_FLUENT_DESKTOP_SVG: return I::Desktop;
    case IDR_FLUENT_DOWNLOADS_SVG: return I::Download;
    case IDR_FLUENT_RECYCLE_SVG: return I::Recycle;
    case IDR_FLUENT_DRIVE_SVG: return I::Drive;
    case IDR_FLUENT_FOLDER_SVG: return I::Folder;
    case IDR_FLUENT_NETWORK_SVG: return I::Network;
    case IDR_FLUENT_SEARCH_SVG: return I::Search;
    case IDR_FLUENT_APPS_SVG: return I::Grid;
    case IDR_FLUENT_PANEL_SVG: return I::Panel;
    case IDR_FLUENT_PANEL_CLOSE_SVG: return I::PanelClose;
    case IDR_FLUENT_PC_SVG: return I::Computer;
    case IDR_FLUENT_TAG_SVG: return I::Tag;
    default: return I::None;
    }
}

std::string_view QuotedAttr(std::string_view tag, std::string_view name) {
    const std::string needle = std::string(name) + "=";
    const size_t pos = tag.find(needle);
    if (pos == std::string_view::npos) return {};
    size_t i = pos + needle.size();
    while (i < tag.size() && (tag[i] == ' ' || tag[i] == '\t')) ++i;
    if (i >= tag.size()) return {};
    const char quote = tag[i];
    if (quote != '"' && quote != '\'') return {};
    const size_t start = i + 1;
    const size_t end = tag.find(quote, start);
    if (end == std::string_view::npos) return {};
    return tag.substr(start, end - start);
}

std::string FirstStopColor(std::string_view gradient) {
    size_t pos = 0;
    while (pos < gradient.size()) {
        const size_t stop = gradient.find("<stop", pos);
        if (stop == std::string_view::npos) break;
        const size_t close = gradient.find('>', stop);
        if (close == std::string_view::npos) break;
        const std::string_view tag = gradient.substr(stop, close - stop);
        const std::string_view color = QuotedAttr(tag, "stop-color");
        if (!color.empty()) return std::string(color);
        pos = close + 1;
    }
    return "#0094f0";
}

std::unordered_map<std::string, std::string> GradientFills(std::string_view svg) {
    std::unordered_map<std::string, std::string> fills;
    size_t pos = 0;
    while (pos < svg.size()) {
        size_t open = svg.find("<linearGradient", pos);
        size_t radial = svg.find("<radialGradient", pos);
        if (open == std::string_view::npos) open = radial;
        else if (radial != std::string_view::npos) open = std::min(open, radial);
        if (open == std::string_view::npos) break;
        const bool linear = svg.compare(open, 15, "<linearGradient") == 0;
        const char* close_tag = linear ? "</linearGradient>" : "</radialGradient>";
        const size_t close = svg.find(close_tag, open);
        if (close == std::string_view::npos) break;
        const std::string_view block = svg.substr(open, close - open);
        const size_t tag_end = block.find('>');
        const std::string_view open_tag = tag_end == std::string_view::npos ? block
                                                                           : block.substr(0, tag_end);
        const std::string_view id = QuotedAttr(open_tag, "id");
        if (!id.empty()) fills.emplace(std::string(id), FirstStopColor(block));
        pos = close + 1;
    }
    return fills;
}

std::string ResolveFill(std::string_view fill,
                        const std::unordered_map<std::string, std::string>& gradients) {
    if (fill.size() >= 6 && fill.substr(0, 5) == "url(#" && fill.back() == ')') {
        const std::string id(fill.substr(5, fill.size() - 6));
        if (const auto it = gradients.find(id); it != gradients.end()) return it->second;
        return "#0094f0";
    }
    if (!fill.empty() && fill != "none") return std::string(fill);
    return "#0094f0";
}

// Direct2D's SVG subset rejects some Color markup (radial matrix transforms,
// fill-opacity overlays). Keep viewBox + path with solid fills from the first
// gradient stop — official geometry, no hand-drawn shapes.
std::string SimplifySvgForD2d(std::string_view svg) {
    std::string view_box = "0 0 24 24";
    const size_t svg_open = svg.find("<svg");
    if (svg_open != std::string_view::npos) {
        const size_t svg_tag_end = svg.find('>', svg_open);
        if (svg_tag_end != std::string_view::npos) {
            const std::string_view vb = QuotedAttr(svg.substr(svg_open, svg_tag_end - svg_open),
                                                   "viewBox");
            if (!vb.empty()) view_box.assign(vb);
        }
    }
    const auto gradients = GradientFills(svg);
    std::string out;
    out.reserve(svg.size());
    out += "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"";
    out += view_box;
    out += "\">";
    size_t pos = 0;
    bool any_path = false;
    while (pos < svg.size()) {
        const size_t path_at = svg.find("<path", pos);
        if (path_at == std::string_view::npos) break;
        const size_t tag_end = svg.find('>', path_at);
        if (tag_end == std::string_view::npos) break;
        const std::string_view tag = svg.substr(path_at, tag_end - path_at);
        pos = tag_end + 1;
        if (!QuotedAttr(tag, "fill-opacity").empty()) continue;
        const std::string_view d = QuotedAttr(tag, "d");
        if (d.empty()) continue;
        const std::string fill = ResolveFill(QuotedAttr(tag, "fill"), gradients);
        const std::string_view fill_rule = QuotedAttr(tag, "fill-rule");
        out += "<path fill=\"";
        out += fill;
        out += "\" d=\"";
        out += d;
        out += '"';
        if (!fill_rule.empty()) {
            out += " fill-rule=\"";
            out += fill_rule;
            out += '"';
        }
        out += "/>";
        any_path = true;
    }
    out += "</svg>";
    return any_path ? out : std::string();
}

bool CreateSvgFromBytes(ID2D1DeviceContext5* dc, const void* bytes, DWORD byte_count,
                        ComPtr<ID2D1SvgDocument>& out) {
    out.reset();
    if (!dc || !bytes || byte_count == 0) return false;
    ComPtr<IStream> stream;
    stream.p = SHCreateMemStream(static_cast<const BYTE*>(bytes), byte_count);
    if (!stream.get()) return false;
    if (FAILED(dc->CreateSvgDocument(stream.get(), D2D1::SizeF(24.0f, 24.0f), &out)) ||
        !out.get()) {
        out.reset();
        return false;
    }
    return true;
}

struct SvgRasterCache {
    using Key = std::tuple<ID2D1SvgDocument*, UINT32, float, float, float, float, float, float>;
    ComPtr<ID2D1Device> device;
    ComPtr<ID2D1DeviceContext5> dc;
    std::map<Key, ComPtr<ID2D1Bitmap1>> images;
};
thread_local std::map<const MainRenderer*, SvgRasterCache> svg_raster_caches;
thread_local bool svg_raster_cache_enabled = true;

bool DrawRasterSvg(const MainRenderer* renderer, ID2D1DeviceContext5* source, ID2D1SvgDocument* svg,
                   float left, float top, float art, float opacity) {
    if (!svg_raster_cache_enabled) return false;
    // At 175% the sidebar's 10 DIP inset lands on a half pixel. Bake the
    // stationary phase into the padded image and always blit on whole pixels.
    // Arbitrary positions during animated layout still use the vector path.
    const float x = std::floor(left), y = std::floor(top);
    const float dx = left - x, dy = top - y;
    D2D1_MATRIX_3X2_F transform;
    source->GetTransform(&transform);
    float dpi_x = 0, dpi_y = 0;
    source->GetDpi(&dpi_x, &dpi_y);
    if (opacity != 1 || art > 64 || art != std::floor(art) ||
        dx * 4 != std::floor(dx * 4) || dy * 4 != std::floor(dy * 4) ||
        transform._11 != 1 || transform._12 != 0 || transform._21 != 0 || transform._22 != 1 ||
        transform._31 != 0 || transform._32 != 0 || dpi_x != 96 || dpi_y != 96 ||
        source->GetAntialiasMode() != D2D1_ANTIALIAS_MODE_PER_PRIMITIVE ||
        source->GetPrimitiveBlend() != D2D1_PRIMITIVE_BLEND_SOURCE_OVER) return false;
    // Retained surfaces can later move by fractional pixels; keep their vectors.
    ComPtr<ID2D1Image> target;
    ComPtr<ID2D1Bitmap1> target_bitmap;
    source->GetTarget(&target);
    if (!target.get() || FAILED(target->QueryInterface(IID_PPV_ARGS(&target_bitmap)))) return false;
    auto& cache = svg_raster_caches[renderer];
    ComPtr<ID2D1Device> device;
    source->GetDevice(&device);
    if (device.get() != cache.device.get()) {
        cache.images.clear(); cache.dc.reset(); cache.device = std::move(device);
    }
    ComPtr<ID2D1SvgElement> root;
    ComPtr<ID2D1SvgPaint> fill;
    D2D1_COLOR_F color{};
    svg->GetRoot(&root);
    if (root.get() && SUCCEEDED(root->GetAttributeValue(L"fill", IID_PPV_ARGS(&fill))) && fill.get())
        fill->GetColor(&color);
    const UINT32 size = static_cast<UINT32>(art) + 2;
    const SvgRasterCache::Key key{svg, size, dx, dy, color.r, color.g, color.b, color.a};
    auto found = cache.images.find(key);
    if (found == cache.images.end()) {
        if (!cache.dc.get()) {
            ComPtr<ID2D1DeviceContext> dc;
            if (!cache.device.get() || FAILED(cache.device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc)) ||
                FAILED(dc->QueryInterface(IID_PPV_ARGS(&cache.dc)))) return false;
        }
        ComPtr<ID2D1Bitmap1> bitmap;
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(cache.dc->CreateBitmap({size, size}, nullptr, 0, properties, &bitmap))) return false;
        cache.dc->SetTarget(bitmap.get());
        cache.dc->BeginDraw(); cache.dc->Clear(D2D1::ColorF(0, 0));
        cache.dc->SetTransform(D2D1::Matrix3x2F::Scale(art / 24, art / 24) *
            D2D1::Matrix3x2F::Translation(1 + dx, 1 + dy));
        cache.dc->DrawSvgDocument(svg);
        const HRESULT result = cache.dc->EndDraw();
        cache.dc->SetTarget(nullptr);
        if (FAILED(result)) return false;
        // At most 32 padded 64px icons: under 545 KiB of pixel payload.
        if (cache.images.size() >= 32) cache.images.clear();
        found = cache.images.emplace(key, std::move(bitmap)).first;
    }
    const auto bounds = D2D1::RectF(x - 1, y - 1, x + art + 1, y + art + 1);
    source->DrawBitmap(found->second.get(), &bounds, 1, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    return true;
}

} // namespace

void ClearFluentSvgRasterCache(const MainRenderer* renderer) {
    svg_raster_caches.erase(renderer);
}

size_t FluentSvgRasterCacheBytes() {
    size_t bytes = 0;
    for (const auto& [_, cache] : svg_raster_caches) {
        for (const auto& [key, image] : cache.images) {
            const auto size = image->GetPixelSize();
            bytes += static_cast<size_t>(size.width) * size.height * 4;
        }
    }
    return bytes;
}

void SetFluentSvgRasterCacheEnabledForTest(bool enabled) {
    svg_raster_caches.clear();
    svg_raster_cache_enabled = enabled;
}

bool MainRenderer::EnsureFluentSvg(int resource_id, bool colorful) {
    if (!colorful && CommandIconForResource(resource_id) != command_icons::Icon::None)
        return compositor_ && compositor_->Dc();
    if (fluent_svg_failed_.count(resource_id)) return false;
    if (const auto it = fluent_svgs_.find(resource_id);
        it != fluent_svgs_.end() && it->second.get() && empty_state_svg_dc_.get()) {
        return true;
    }
    if (!compositor_ || !compositor_->Dc()) return false;
    if (!empty_state_svg_dc_.get() &&
        FAILED(compositor_->Dc()->QueryInterface(IID_PPV_ARGS(&empty_state_svg_dc_)))) {
        return false;
    }

    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
    if (!resource) {
        fluent_svg_failed_.insert(resource_id);
        return false;
    }
    const HGLOBAL loaded = LoadResource(module, resource);
    const DWORD byte_count = SizeofResource(module, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || byte_count == 0) {
        fluent_svg_failed_.insert(resource_id);
        return false;
    }

    ComPtr<ID2D1SvgDocument> document;
    if (!CreateSvgFromBytes(empty_state_svg_dc_.get(), bytes, byte_count, document)) {
        const std::string simplified = SimplifySvgForD2d(
            std::string_view(static_cast<const char*>(bytes), byte_count));
        if (simplified.empty() ||
            !CreateSvgFromBytes(empty_state_svg_dc_.get(), simplified.data(),
                                static_cast<DWORD>(simplified.size()), document)) {
            fluent_svg_failed_.insert(resource_id);
            return false;
        }
    }

    fluent_svgs_[resource_id] = std::move(document);
    return true;
}

bool MainRenderer::DrawFluentSvg(int resource_id, const D2D1_RECT_F& bounds, float opacity,
                                  const D2D1_COLOR_F* foreground, bool colorful) {
    const auto command = CommandIconForResource(resource_id);
    if (!colorful && command != command_icons::Icon::None) {
        auto* dc = compositor_ ? compositor_->Dc() : nullptr;
        if (!dc || !brTextSecondary_.get()) return false;
        if (!paneHeaderStroke_.get()) command_icons::CreateStrokeStyle(dc, &paneHeaderStroke_);
        const auto saved_color = brTextSecondary_->GetColor();
        if (foreground) brTextSecondary_->SetColor(*foreground);
        const bool drawn = command_icons::Draw(dc, brTextSecondary_.get(), paneHeaderStroke_.get(),
                                                command, bounds, opacity);
        brTextSecondary_->SetColor(saved_color);
        return drawn;
    }
    if (!EnsureFluentSvg(resource_id, colorful)) return false;
    ID2D1SvgDocument* svg = fluent_svgs_.at(resource_id).get();
    ComPtr<ID2D1SvgElement> root;
    svg->GetRoot(&root);
    opacity = std::clamp(opacity, 0.0f, 1.0f);
    if (root.get()) root->SetAttributeValue(L"opacity", opacity);
    if (root.get() && foreground && ((resource_id >= IDR_FILES_NEW_SVG &&
        resource_id <= IDR_FILES_FILTER_SVG) || resource_id == IDR_FILES_STATUS_CENTER_SVG ||
        resource_id == IDR_FILES_GROUP_SVG || resource_id == IDR_TOOLBAR_CUSTOMIZE_SVG)) {
        ComPtr<ID2D1SvgPaint> fill;
        if (SUCCEEDED(root->GetAttributeValue(L"fill", IID_PPV_ARGS(&fill))) && fill.get())
            fill->SetColor(foreground);
    }

    const float art = std::min(bounds.right - bounds.left, bounds.bottom - bounds.top);
    if (art <= 1.0f) return false;
    const float left = (bounds.left + bounds.right - art) * 0.5f;
    const float top = (bounds.top + bounds.bottom - art) * 0.5f;

    if (DrawRasterSvg(this, empty_state_svg_dc_.get(), svg, left, top, art, opacity)) return true;
    svg->SetViewportSize(D2D1::SizeF(24.0f, 24.0f));
    D2D1_MATRIX_3X2_F previous{};
    empty_state_svg_dc_->GetTransform(&previous);
    empty_state_svg_dc_->SetTransform(
        D2D1::Matrix3x2F::Scale(art / 24.0f, art / 24.0f) *
        D2D1::Matrix3x2F::Translation(left, top) * previous);
    empty_state_svg_dc_->DrawSvgDocument(svg);
    empty_state_svg_dc_->SetTransform(previous);
    return true;
}

int FluentSvgIdForGlyph(std::wstring_view glyph) {
    if (glyph.empty()) return 0;
    if (glyph == L"\xE80F") return IDR_FLUENT_HOME_SVG;
    if (glyph == L"\xE753") return IDR_ONEDRIVE_SVG;
    if (glyph == L"\xE735") return IDR_FLUENT_STAR_SVG;
    if (glyph == L"\xE823") return IDR_FLUENT_HISTORY_SVG;
    if (glyph == L"\xE7F4") return IDR_FLUENT_DESKTOP_SVG;
    if (glyph == L"\xE896") return IDR_FLUENT_DOWNLOADS_SVG;
    if (glyph == L"\xE75C") return IDR_FLUENT_RECYCLE_SVG;
    if (glyph == L"\xE7F1") return IDR_FLUENT_DRIVE_SVG;
    if (glyph == L"\xE8B7") return IDR_FLUENT_FOLDER_SVG;
    if (glyph == L"\xE968") return IDR_FLUENT_NETWORK_SVG;
    if (glyph == L"\xE721") return IDR_FLUENT_SEARCH_SVG;
    // "This PC": monitor on a stand next to a tower, the way Explorer draws it.
    if (glyph == L"\xE977") return IDR_FLUENT_PC_SVG;
    if (glyph == L"\xE8EF") return IDR_FLUENT_COPY_SVG;
    if (glyph == L"\xE8A9") return IDR_FLUENT_APPS_SVG;
    if (glyph == L"\xE8F1") return IDR_FLUENT_LIBRARY_SVG;
    if (glyph == L"\xE713") return IDR_FLUENT_SETTINGS_SVG;
    if (glyph == L"\xE8EC") return IDR_FLUENT_TAG_SVG;
    if (glyph == L"\xE8A0") return IDR_FLUENT_PANEL_SVG;
    if (glyph == L"\xE89F") return IDR_FLUENT_PANEL_CLOSE_SVG;
    return 0;
}

} // namespace pulse::ui
