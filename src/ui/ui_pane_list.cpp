// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "search_banner_layout.h"
#include "listing_recovery.h"
#include "pane_comparison_badge.h"
#include "banner_reveal.h"
#include "animation_clock.h"
// ui_pane_list.cpp — Pane, list, empty states, columns, and icons.
#include "ui_renderer.h"
#include "../common/frame_profile.h"
#include "cloud_status.h"
#include "../fs/cloud_sync_probe.h"
#include "../fs/device_path.h"
#include "ui_renderer_internal.h"
#include "item_reflow_rows.h"
#include "../common/localization.h"
#include "tab_shape.h"
#include "typography.h"
#include "details_column_widths.h"
#include "details_column_labels.h"
#include "home_layout.h"
#include "pane_header_icons.h"
#include "photo_layout.h"
#include <bit>
#include "toolbar_layout.h"
#include "../common/resource_ids.h"
#include "../model/places.h"
#include "../model/search_query.h"
#include "../common/text_format.h"
#include <windowsx.h>
#include <d2d1effects.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <span>
#include <string_view>

namespace pulse::ui {

namespace {
D2D1_COLOR_F GitStatusInk(wchar_t status, bool dark, D2D1_COLOR_F fallback) {
    // VS Code's built-in Git decoration palette for light and dark themes.
    switch (status) {
    case L'M': return HexColor(dark ? 0xE2C08D : 0x895503);
    case L'D': return HexColor(dark ? 0xC74E39 : 0xAD0707);
    case L'U':
    case L'R': return HexColor(dark ? 0x73C991 : 0x007100);
    case L'A': return HexColor(dark ? 0x81B88B : 0x587C0C);
    case L'!': return HexColor(dark ? 0xE4676B : 0xAD0707);
    default: return fallback;
    }
}
}

float MainRenderer::ListRowHeightDip(const PaneViewModel& vm) const {
    if (DetailsShowsSnippet(vm)) return std::max(row_height_dip_, kDetailsSnippetMinRowDip);
    return row_height_dip_;
}

bool MainRenderer::EnsureEmptyStateSvg() {
    if (empty_state_svg_.get() && empty_state_svg_dc_.get()) return true;
    if (!compositor_ || !compositor_->Dc()) return false;

    if (FAILED(compositor_->Dc()->QueryInterface(IID_PPV_ARGS(&empty_state_svg_dc_))))
        return false;

    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_EMPTY_FOLDER_SVG), RT_RCDATA);
    if (!resource) return false;
    const HGLOBAL loaded = LoadResource(module, resource);
    const DWORD byteCount = SizeofResource(module, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || byteCount == 0) return false;

    ComPtr<IStream> stream;
    stream.p = SHCreateMemStream(static_cast<const BYTE*>(bytes), byteCount);
    if (!stream.get()) return false;
    if (FAILED(empty_state_svg_dc_->CreateSvgDocument(
            stream.get(), D2D1::SizeF(512.0f, 360.0f), &empty_state_svg_))) {
        empty_state_svg_.reset();
        return false;
    }

    ComPtr<ID2D1SvgElement> background;
    if (SUCCEEDED(empty_state_svg_->FindElementById(L"background", &background)) &&
        background.get()) {
        background->SetAttributeValue(L"display", D2D1_SVG_DISPLAY_NONE);
    }
    return true;
}

bool MainRenderer::DrawEmptyStateSvg(const D2D1_RECT_F& bounds, float opacity) {
    if (!EnsureEmptyStateSvg()) return false;
    ComPtr<ID2D1SvgElement> root;
    empty_state_svg_->GetRoot(&root);
    if (root.get())
        root->SetAttributeValue(L"opacity", std::clamp(opacity, 0.0f, 1.0f));
    const float availableWidth = std::max(0.0f, bounds.right - bounds.left);
    const float artWidth = std::min(availableWidth, 280.0f * scale_);
    if (artWidth <= 1.0f) return false;
    const float artHeight = artWidth * 360.0f / 512.0f;
    const float left = (bounds.left + bounds.right - artWidth) * 0.5f;
    const float top = (bounds.top + bounds.bottom - artHeight) * 0.5f;

    empty_state_svg_->SetViewportSize(D2D1::SizeF(512.0f, 360.0f));
    D2D1_MATRIX_3X2_F previous{};
    empty_state_svg_dc_->GetTransform(&previous);
    empty_state_svg_dc_->SetTransform(
        D2D1::Matrix3x2F::Scale(artWidth / 512.0f, artHeight / 360.0f) *
        D2D1::Matrix3x2F::Translation(left, top) * previous);
    empty_state_svg_dc_->DrawSvgDocument(empty_state_svg_.get());
    empty_state_svg_dc_->SetTransform(previous);
    return true;
}

bool MainRenderer::EnsureNoSelectionSvg() {
    if (no_selection_svg_.get() && empty_state_svg_dc_.get()) return true;
    if (!compositor_ || !compositor_->Dc()) return false;

    if (!empty_state_svg_dc_.get() &&
        FAILED(compositor_->Dc()->QueryInterface(IID_PPV_ARGS(&empty_state_svg_dc_))))
        return false;

    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_NO_SELECTION_SVG), RT_RCDATA);
    if (!resource) return false;
    const HGLOBAL loaded = LoadResource(module, resource);
    const DWORD byteCount = SizeofResource(module, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || byteCount == 0) return false;

    ComPtr<IStream> stream;
    stream.p = SHCreateMemStream(static_cast<const BYTE*>(bytes), byteCount);
    if (!stream.get()) return false;
    if (FAILED(empty_state_svg_dc_->CreateSvgDocument(
            stream.get(), D2D1::SizeF(320.0f, 240.0f), &no_selection_svg_))) {
        no_selection_svg_.reset();
        return false;
    }
    return true;
}

bool MainRenderer::DrawNoSelectionSvg(const D2D1_RECT_F& bounds, float opacity) {
    if (!EnsureNoSelectionSvg()) return false;
    ComPtr<ID2D1SvgElement> root;
    no_selection_svg_->GetRoot(&root);
    if (root.get())
        root->SetAttributeValue(L"opacity", std::clamp(opacity, 0.0f, 1.0f));
    const float availableWidth = std::max(0.0f, bounds.right - bounds.left);
    const float availableHeight = std::max(0.0f, bounds.bottom - bounds.top);
    if (availableWidth <= 1.0f || availableHeight <= 1.0f) return false;
    // Fit the 320x240 art into the caller layout rect (details or pane empty).
    const float artWidth = std::min(availableWidth, availableHeight * 320.0f / 240.0f);
    const float artHeight = artWidth * 240.0f / 320.0f;
    const float left = (bounds.left + bounds.right - artWidth) * 0.5f;
    const float top = (bounds.top + bounds.bottom - artHeight) * 0.5f;

    no_selection_svg_->SetViewportSize(D2D1::SizeF(320.0f, 240.0f));
    D2D1_MATRIX_3X2_F previous{};
    empty_state_svg_dc_->GetTransform(&previous);
    empty_state_svg_dc_->SetTransform(
        D2D1::Matrix3x2F::Scale(artWidth / 320.0f, artHeight / 240.0f) *
        D2D1::Matrix3x2F::Translation(left, top) * previous);
    empty_state_svg_dc_->DrawSvgDocument(no_selection_svg_.get());
    empty_state_svg_dc_->SetTransform(previous);
    return true;
}

bool MainRenderer::EnsureCuratedEmptyStateSvg(bool starred) {
    ComPtr<ID2D1SvgDocument>& document = starred ? starred_empty_svg_ : recent_empty_svg_;
    if (document.get() && empty_state_svg_dc_.get()) return true;
    if (!compositor_ || !compositor_->Dc()) return false;
    if (!empty_state_svg_dc_.get() &&
        FAILED(compositor_->Dc()->QueryInterface(IID_PPV_ARGS(&empty_state_svg_dc_)))) {
        return false;
    }

    const int resource_id = starred ? IDR_STARRED_EMPTY_SVG : IDR_RECENT_EMPTY_SVG;
    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(
        module, MAKEINTRESOURCEW(resource_id), RT_RCDATA);
    if (!resource) return false;
    const HGLOBAL loaded = LoadResource(module, resource);
    const DWORD byte_count = SizeofResource(module, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || byte_count == 0) return false;

    ComPtr<IStream> stream;
    stream.p = SHCreateMemStream(static_cast<const BYTE*>(bytes), byte_count);
    if (!stream.get()) return false;
    if (FAILED(empty_state_svg_dc_->CreateSvgDocument(
            stream.get(), D2D1::SizeF(512.0f, 360.0f), &document))) {
        document.reset();
        return false;
    }
    return true;
}

bool MainRenderer::DrawCuratedEmptyStateSvg(bool starred, const D2D1_RECT_F& bounds,
                                             float opacity) {
    if (!EnsureCuratedEmptyStateSvg(starred)) return false;
    ComPtr<ID2D1SvgDocument>& document = starred ? starred_empty_svg_ : recent_empty_svg_;
    ComPtr<ID2D1SvgElement> root;
    document->GetRoot(&root);
    if (root.get())
        root->SetAttributeValue(L"opacity", std::clamp(opacity, 0.0f, 1.0f));
    const float available_width = std::max(0.0f, bounds.right - bounds.left);
    const float art_width = std::min(available_width, 280.0f * scale_);
    if (art_width <= 1.0f) return false;
    const float art_height = art_width * 360.0f / 512.0f;
    const float left = (bounds.left + bounds.right - art_width) * 0.5f;
    const float top = (bounds.top + bounds.bottom - art_height) * 0.5f;

    document->SetViewportSize(D2D1::SizeF(512.0f, 360.0f));
    D2D1_MATRIX_3X2_F previous{};
    empty_state_svg_dc_->GetTransform(&previous);
    empty_state_svg_dc_->SetTransform(
        D2D1::Matrix3x2F::Scale(art_width / 512.0f, art_height / 360.0f) *
        D2D1::Matrix3x2F::Translation(left, top) * previous);
    empty_state_svg_dc_->DrawSvgDocument(document.get());
    empty_state_svg_dc_->SetTransform(previous);
    return true;
}

bool MainRenderer::EnsureExcludeEmptySvg() {
    if (exclude_empty_svg_.get() && empty_state_svg_dc_.get()) return true;
    if (!compositor_ || !compositor_->Dc()) return false;
    if (!empty_state_svg_dc_.get() &&
        FAILED(compositor_->Dc()->QueryInterface(IID_PPV_ARGS(&empty_state_svg_dc_)))) {
        return false;
    }

    const HMODULE module = GetModuleHandleW(nullptr);
    const HRSRC resource = FindResourceW(
        module, MAKEINTRESOURCEW(IDR_EXCLUDE_EMPTY_SVG), RT_RCDATA);
    if (!resource) return false;
    const HGLOBAL loaded = LoadResource(module, resource);
    const DWORD byte_count = SizeofResource(module, resource);
    const void* bytes = loaded ? LockResource(loaded) : nullptr;
    if (!bytes || byte_count == 0) return false;

    ComPtr<IStream> stream;
    stream.p = SHCreateMemStream(static_cast<const BYTE*>(bytes), byte_count);
    if (!stream.get()) return false;
    if (FAILED(empty_state_svg_dc_->CreateSvgDocument(
            stream.get(), D2D1::SizeF(512.0f, 360.0f), &exclude_empty_svg_))) {
        exclude_empty_svg_.reset();
        return false;
    }
    return true;
}

bool MainRenderer::DrawExcludeEmptySvg(const D2D1_RECT_F& bounds, float opacity) {
    if (!EnsureExcludeEmptySvg()) return false;
    ComPtr<ID2D1SvgElement> root;
    exclude_empty_svg_->GetRoot(&root);
    if (root.get())
        root->SetAttributeValue(L"opacity", std::clamp(opacity, 0.0f, 1.0f));
    const float available_width = std::max(0.0f, bounds.right - bounds.left);
    const float available_height = std::max(0.0f, bounds.bottom - bounds.top);
    if (available_width <= 1.0f || available_height <= 1.0f) return false;
    float art_width = available_width;
    float art_height = art_width * 360.0f / 512.0f;
    if (art_height > available_height) {
        art_height = available_height;
        art_width = art_height * 512.0f / 360.0f;
    }
    const float left = (bounds.left + bounds.right - art_width) * 0.5f;
    const float top = (bounds.top + bounds.bottom - art_height) * 0.5f;

    exclude_empty_svg_->SetViewportSize(D2D1::SizeF(512.0f, 360.0f));
    D2D1_MATRIX_3X2_F previous{};
    empty_state_svg_dc_->GetTransform(&previous);
    empty_state_svg_dc_->SetTransform(
        D2D1::Matrix3x2F::Scale(art_width / 512.0f, art_height / 360.0f) *
        D2D1::Matrix3x2F::Translation(left, top) * previous);
    empty_state_svg_dc_->DrawSvgDocument(exclude_empty_svg_.get());
    empty_state_svg_dc_->SetTransform(previous);
    return true;
}
D2D1_RECT_F MainRenderer::PaneListRect(const D2D1_RECT_F& pane_bounds, float extra_top,
                                       ViewMode mode) const {
    D2D1_RECT_F list = pane_bounds;
    list.top += pane_header_height_ + extra_top +
                (ShowsColumnHeader(mode) ? column_header_height_ : 0.0f);
    if (list.top > list.bottom) list.top = list.bottom;
    return list;
}

D2D1_RECT_F MainRenderer::PaneListRect(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds) const {
    const D2D1_RECT_F pane_bounds = PaneBodyBounds(vm, full_bounds);
    return PaneListRect(pane_bounds,
        PaneExtraTop(vm, scale_, pane_bounds.right - pane_bounds.left, compositor_), vm.view_mode);
}

D2D1_RECT_F MainRenderer::FilterBoxRect(const D2D1_RECT_F& pane_bounds, float expand, bool recycle) const {
    const float width = pane_bounds.right;
    const float left = EffectiveSidebarWidth(width);
    return MakeToolbarLayout(width, scale_, ToolbarTop(), margin_,
        NewButtonWidthPx(width-left < 600*scale_), left, expand, false, EmptyRecycleButtonWidthPx(recycle), toolbar_order_).filter;
}

D2D1_RECT_F MainRenderer::PaneViewButtonRect(const D2D1_RECT_F& pane_bounds,
                                              float filter_expand) const {
    (void)filter_expand;
    const float right = pane_bounds.right - 8*scale_;
    return D2D1::RectF(right-kCommandIconButtonDip*scale_,pane_bounds.top+4*scale_,
        right,pane_bounds.top+pane_header_height_-4*scale_);
}

D2D1_RECT_F MainRenderer::PaneSplitButtonRect(const D2D1_RECT_F& pane_bounds) const {
    const auto rc = StepLeftHeaderButton(PaneViewButtonRect(pane_bounds), scale_);
    return rc.left >= pane_bounds.left + 48 * scale_ ? rc : D2D1_RECT_F{};
}

D2D1_RECT_F MainRenderer::PaneMediumIconsRect(const D2D1_RECT_F& pane_bounds,
                                               float filter_expand) const {
    (void)filter_expand;
    const auto split = PaneSplitButtonRect(pane_bounds);
    if (split.right <= split.left) return {};
    const auto rc = StepLeftHeaderButton(split, scale_);
    return rc.left >= pane_bounds.left + 80 * scale_ ? rc : D2D1_RECT_F{};
}
D2D1_RECT_F MainRenderer::PaneDetailsRect(const D2D1_RECT_F& pane_bounds,
                                                float filter_expand) const {
    const auto medium = PaneMediumIconsRect(pane_bounds, filter_expand);
    if (medium.right <= medium.left) return {};
    const auto rc = StepLeftHeaderButton(medium, scale_);
    return rc.left >= pane_bounds.left + 80 * scale_ ? rc : D2D1_RECT_F{};
}

D2D1_RECT_F MainRenderer::PaneHeaderTextRect(const D2D1_RECT_F& pane_bounds) const {
    float controls_left = PaneViewButtonRect(pane_bounds).left;
    for (const auto rc : {PaneSplitButtonRect(pane_bounds), PaneMediumIconsRect(pane_bounds),
                          PaneDetailsRect(pane_bounds)}) {
        if (rc.right > rc.left) controls_left = std::min(controls_left, rc.left);
    }
    const float left = DetailsContentRect(pane_bounds, scale_).left + margin_ + 8 * scale_;
    return D2D1::RectF(left, pane_bounds.top, std::max(left, controls_left - 8 * scale_),
                      pane_bounds.top + pane_header_height_);
}

D2D1_RECT_F MainRenderer::FilterClearRect(const D2D1_RECT_F& pane_bounds, float expand) const {
    auto rc = FilterBoxRect(pane_bounds, expand);
    rc.left = rc.right - 30.0f * scale_;
    rc.right -= 3.0f * scale_;
    rc.top += 3.0f * scale_;
    rc.bottom -= 3.0f * scale_;
    return rc;
}

D2D1_RECT_F MainRenderer::FilterEditRect(const D2D1_RECT_F& pane_bounds, float expand, bool has_text, bool recycle) const {
    D2D1_RECT_F rc = FilterBoxRect(pane_bounds, expand, recycle);
    rc.left = std::min(rc.right, rc.left + kFilterLeadingDip * scale_);
    rc.right = std::max(rc.left, rc.right - (has_text ? kFilterClearInsetDip : 10.0f) * scale_);
    return rc;
}

namespace {
MainRenderer::DetailsColumnLayout ColumnArea(const D2D1_RECT_F& bounds, float scale, float margin) {
    const auto content = DetailsContentRect(bounds, scale);
    MainRenderer::DetailsColumnLayout columns;
    columns.left = content.left + margin;
    columns.right = std::max(columns.left, content.right - margin * 3.0f);
    return columns;
}

// Fit both renderers so the last glyph is visible with either text backend.
float ColumnTextWidth(Compositor* compositor, IDWriteTextFormat* format, const std::wstring& text) {
    float luma = 0.0f;
    compositor->MeasureLumaText(text, format, luma);
    return std::max(luma, MeasureTextWidth(compositor->DwriteFactory(), format, text));
}
}

MainRenderer::DetailsColumnLayout MainRenderer::DetailsColumns(
    const D2D1_RECT_F& pane_bounds, const PaneViewModel& vm) const {
    if (vm.UsesConfiguredColumns()) {
        auto configured = ColumnArea(pane_bounds, scale_, margin_);
        configured.count = 1;
        configured.kinds[0] = ColumnKind::Name;
        const auto automatic = AutoColumnWidths();
        const bool show_status = vm.ShowStatusColumn() || vm.details_columns.show_cloud_on_local;
        float metadata = 0.0f;
        for (const auto kind : vm.details_columns.order) {
            if (kind == ColumnKind::Name || (kind == ColumnKind::Cloud && !show_status)) continue;
            float width = vm.details_columns.widths[static_cast<size_t>(kind)];
            if (width == 0.0f) {
                switch (kind) {
                case ColumnKind::Date: width = automatic.date; break;
                case ColumnKind::Type: width = automatic.type; break;
                case ColumnKind::Size: width = automatic.size; break;
                case ColumnKind::Cloud: width = 80.0f; break;
                case ColumnKind::DateTaken: width = 166.0f; break;
                case ColumnKind::Bitrate:
                case ColumnKind::SampleRate:
                case ColumnKind::Dimensions: width = 128.0f; break;
                default: width = 96.0f; break;
                }
            }
            const int index = configured.count++;
            configured.kinds[static_cast<size_t>(index)] = kind;
            configured.widths[static_cast<size_t>(index)] = std::max(width * scale_, ConfiguredColumnMinimumWidth(kind));
            metadata += configured.widths[static_cast<size_t>(index)];
        }
        const float total = std::max(0.0f, configured.right - configured.left);
        // Keep the leading configured columns on narrow panes. Saved order and
        // visibility survive a resize, even while trailing columns cannot fit.
        const float min_name = ConfiguredColumnMinimumWidth(ColumnKind::Name);
        while (configured.count > 1 && metadata + min_name > total) {
            metadata -= configured.widths[static_cast<size_t>(--configured.count)];
        }
        configured.widths[0] = std::max(0.0f, total - metadata);
        configured.cloud_width = configured.Width(ColumnKind::Cloud);
        configured.cloud_left = configured.Left(ColumnKind::Cloud);
        return configured;
    }
    auto columns = DetailsColumns(pane_bounds, vm.details_column_dividers, vm.HasPathColumn(),
                                  vm.search_column_dividers, vm.ShowStatusColumn());
    // Explicit divider positions remain a manual override. A drag starts by
    // capturing this measured layout, so the first movement does not jump.
    const bool manual = vm.HasPathColumn()
        ? std::any_of(vm.search_column_dividers.begin(), vm.search_column_dividers.end(), [](float v) { return v > 1.0f; })
        : std::any_of(vm.details_column_dividers.begin(), vm.details_column_dividers.end(), [](float v) { return v > 1.0f; });
    if (manual || !columns.Has(ColumnKind::Date) || !columns.Has(ColumnKind::Type) ||
        !columns.Has(ColumnKind::Size) || vm.view_mode != ViewMode::Details ||
        !compositor_ || !compositor_->TextFormat()) return columns;
    const auto automatic = AutoColumnWidths();
    // Reserve the sort indicator on every header to keep widths stable when sorting.
    const auto initial_width = [&](float dip, const std::wstring& label) {
        return std::max(dip * scale_, ColumnTextWidth(compositor_, compositor_->HeaderFormat(), label) + 35.0f * scale_);
    };
    std::array<float, 3> measured{
        initial_width(automatic.date, vm.date_column_label.empty() ? l10n::Get(l10n::StringId::ColumnModified)
                                                                  : vm.date_column_label),
        initial_width(automatic.type, l10n::Get(l10n::StringId::ColumnType)),
        initial_width(automatic.size, l10n::Get(l10n::StringId::ColumnSize))};
    // Bound work for very large directories and paged searches. Only resident
    // rows near the viewport are inspected; sizing must never fetch disk data.
    const size_t start = static_cast<size_t>(std::max(0.0f, vm.scroll_y) /
        std::max(1.0f, ListRowHeightDip(vm) * scale_));
    const size_t end = std::min(vm.EntryCount(), start + 128);
    for (size_t row = start; row < end; ++row) {
        const int source = vm.SourceIndex(static_cast<int>(row));
        if (source < 0 || (vm.content_results && !vm.content_results->Ready(source))) continue;
        const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
        measured[0] = std::max(measured[0], CellTextWidth(entry.date_text) + 20.0f * scale_);
        measured[1] = std::max(measured[1], CellTextWidth(entry.type_text) +
            (20.0f + TypeChipWidthDip(TypeChipLabel(entry.name, entry.is_dir))) * scale_);
        measured[2] = std::max(measured[2], CellTextWidth(entry.size_text) + 20.0f * scale_);
    }
    FitDetailsMetadata(columns.widths, columns.count, measured, scale_, columns.cloud_width);
    columns.cloud_left = columns.Left(ColumnKind::Cloud);
    return columns;
}

float MainRenderer::ConfiguredColumnMinimumWidth(ColumnKind kind) const {
    return kind == ColumnKind::Name ? kDetailsFitNameDip * scale_ :
        std::max(24.0f * scale_, CellTextWidth(DetailsColumnLabel(kind)) + 20.0f * scale_);
}

void MainRenderer::ColumnWidths::ApplyLayout(model::DetailsColumnPrefs layout) {
    if (!layout.configured) details = {};
    configured = std::move(layout);
}

void MainRenderer::AutoFitColumn(const D2D1_RECT_F& pane_bounds, const PaneViewModel& vm,
                                 int divider_index, ColumnWidths widths) const {
    if (!vm.UsesConfiguredColumns()) {
        AutoFitColumnDivider(pane_bounds, widths.details, vm.HasPathColumn(), widths.paths,
                             divider_index, vm.ShowStatusColumn());
        return;
    }
    const auto columns = DetailsColumns(pane_bounds, vm);
    if (divider_index < 0 || divider_index >= columns.count) return;
    for (int side = divider_index; side <= std::min(divider_index + 1, columns.count - 1); ++side)
        widths.configured.widths[static_cast<size_t>(columns.kinds[static_cast<size_t>(side)])] = 0.0f;
}

MainRenderer::ColumnAutoWidths MainRenderer::AutoColumnWidths() const {
    using pulse::l10n::StringId;
    const auto* language = pulse::l10n::LocaleName();
    if (auto_widths_scale_ == scale_ && auto_widths_language_ == language)
        return auto_widths_;
    ColumnAutoWidths out;
    IDWriteFactory2* factory = compositor_ ? compositor_->DwriteFactory() : nullptr;
    IDWriteTextFormat* fmt = compositor_ ? compositor_->TextFormat() : nullptr;
    IDWriteTextFormat* header = compositor_ ? compositor_->HeaderFormat() : nullptr;
    if (factory && fmt && header && scale_ > 0.0f) {
        auto measure = [&](IDWriteTextFormat* format, const std::wstring& text) {
            return ColumnTextWidth(compositor_, format, text) / scale_;
        };
        const float pad = 16.0f + 4.0f;   // 8 DIP inset per side + rounding slack
        const float sort_icon = 15.0f;    // header chevron when the column is sorted
        auto header_w = [&](StringId id) { return measure(header, pulse::l10n::Get(id)) + sort_icon; };
        std::vector<std::wstring> dates;
        if (list_smart_date_) {
            dates = SmartDateSamples();
        } else {
            dates = {L"2026-12-30 23:59"};
        }
        float date = header_w(StringId::ColumnModified);
        for (const auto& d : dates) date = std::max(date, measure(fmt, d));
        float type = std::max(header_w(StringId::ColumnType), measure(fmt, L"\u2014"));
        const StringId kinds[] = {StringId::TypeFolder, StringId::TypeFile, StringId::TypeTextDocument,
            StringId::TypeImage, StringId::TypeVideo, StringId::TypeAudio, StringId::TypeArchive,
            StringId::TypeApplication, StringId::Unavailable};
        const float chip = TypeChipWidthDip(L"XLSX");
        for (StringId id : kinds) type = std::max(type, measure(fmt, pulse::l10n::Get(id)) + chip);
        type = std::max(type, measure(fmt, pulse::l10n::Get(StringId::TypeAutocadFile)) + chip);
        float size = std::max(header_w(StringId::ColumnSize), measure(fmt, L"1023.9") + kSizeUnitDip);
        out.date = std::clamp(date + pad, 72.0f, 176.0f);
        out.type = std::clamp(type + pad, 64.0f, 196.0f);
        out.size = std::clamp(size + pad, 60.0f, 112.0f);
    }
    auto_widths_ = out;
    auto_widths_scale_ = scale_;
    auto_widths_language_ = language;
    return out;
}

float MainRenderer::TypeChipWidthDip(const std::wstring& chip) const {
    if (chip.empty()) return 0.0f;
    float w = 0.0f;
    if (compositor_ && compositor_->SmallFormat()) {
        // Uniform minimum (the width of "XLSX") so the type text after the chip
        // lines up across DWG / BAK / PDF / DWL2 rows; longer extensions still grow.
        w = std::max(CellTextWidth(chip, true), CellTextWidth(L"XLSX", true));
        w /= std::max(0.01f, scale_);
    } else {
        w = 8.0f * static_cast<float>(std::max<size_t>(chip.size(), 4));
    }
    return w + 2.0f * kTypeChipPadDip + kTypeChipGapDip;
}

float MainRenderer::CellTextWidth(const std::wstring& text, bool small_text) const {
    if (text.empty() || !compositor_) return 0.0f;
    IDWriteTextFormat* fmt = small_text ? compositor_->SmallFormat() : compositor_->TextFormat();
    if (!fmt) return 0.0f;
    if (cell_text_widths_scale_ != scale_ || cell_text_widths_[0].size() + cell_text_widths_[1].size() > 8192) {
        for (auto& cache : cell_text_widths_) cache.clear();
        cell_text_widths_scale_ = scale_;
    }
    auto& cache = cell_text_widths_[small_text ? 1 : 0];
    if (const auto it = cache.find(text); it != cache.end()) return it->second;
    const float width = ColumnTextWidth(compositor_, fmt, text);
    cache.emplace(text, width);
    return width;
}

namespace {
// Stored widths are manual DIP widths; 0 (or a legacy ratio <= 1) is automatic.
float ManualWidthDip(float stored) { return stored > 1.0f ? stored : 0.0f; }
}

MainRenderer::DetailsColumnLayout MainRenderer::DetailsColumns(
    const D2D1_RECT_F& pane_bounds,
    const std::array<float, 4>& dividers,
    bool search_view,
    const std::array<float, 5>& search_dividers, bool cloud_status) const {
    auto out = ColumnArea(pane_bounds, scale_, margin_);
    out.cloud_width = cloud_status ? CloudStatusColumnWidth(out.right - out.left, scale_) : 0.0f;
    if (out.cloud_width > 0.0f) {
        const float manual_cloud = ManualWidthDip(search_view ? search_dividers[4] : dividers[3]);
        if (manual_cloud > 0.0f)
            out.cloud_width = std::clamp(manual_cloud * scale_, 48.0f * scale_,
                std::max(48.0f * scale_, out.right - out.left - 128.0f * scale_));
    }
    const float total = out.right - out.left - out.cloud_width;
    out.count = 1;
    out.kinds[0] = ColumnKind::Name;
    out.widths[0] = std::max(0.0f, total);
    if (total <= 0.0f) return out;

    const ColumnAutoWidths fitted = AutoColumnWidths();
    const float manual_date = ManualWidthDip(search_view ? search_dividers[1] : dividers[0]);
    const float manual_type = ManualWidthDip(search_view ? search_dividers[2] : dividers[1]);
    const float manual_size = ManualWidthDip(search_view ? search_dividers[3] : dividers[2]);
    struct Meta { ColumnKind kind; float width; float automatic; };
    std::array<Meta, 3> metadata{{
        {ColumnKind::Date, (manual_date > 0.0f ? manual_date : fitted.date) * scale_, fitted.date * scale_},
        {ColumnKind::Type, (manual_type > 0.0f ? manual_type : fitted.type) * scale_, fitted.type * scale_},
        {ColumnKind::Size, (manual_size > 0.0f ? manual_size : fitted.size) * scale_, fitted.size * scale_}}};
    std::span<Meta> meta = metadata;
    auto meta_sum = [&] { float sum = 0.0f; for (const auto& m : meta) sum += m.width; return sum; };
    auto automatic_sum = [&] { float sum = 0.0f; for (const auto& m : meta) sum += m.automatic; return sum; };
    // Column visibility depends on the viewport, never on a divider drag.
    // Otherwise captured widths can reveal a hidden column on mouse-down,
    // or a growing column can remove the divider currently being dragged.
    const float min_name = kDetailsFitNameDip * scale_;
    const float min_path = kDetailsFitPathDip * scale_;
    bool path_column = search_view;
    const float automatic_total = out.right - out.left -
        (out.cloud_width > 0.0f ? CloudStatusColumnWidth(out.right - out.left, scale_) : 0.0f);
    if (search_view && automatic_total - automatic_sum() < min_name + min_path) {
        path_column = false;
        out.two_line = true;
    }
    // Drop Type first, then Date. Size always remains visible.
    const float min_flexible = min_name + (path_column ? min_path : 0.0f);
    if (automatic_total - automatic_sum() < min_flexible) {
        meta[1] = meta[2];
        meta = meta.first(2);
        if (automatic_total - automatic_sum() < min_flexible) meta = meta.last(1);
    }
    const float floor_flex = (kDetailsMinNameDip + (path_column ? kDetailsMinPathDip : 0.0f)) * scale_;
    const float available = std::max(0.0f, total - floor_flex);
    if (meta_sum() > available) {
        // A narrower window may no longer fit saved widths. Keep visible
        // metadata readable and compress only its surplus above the floor.
        const float floor_meta = std::min(48.0f * scale_, available / static_cast<float>(meta.size()));
        float surplus = 0.0f;
        for (const auto& m : meta) surplus += std::max(0.0f, m.width - floor_meta);
        const float factor = surplus > 0.0f
            ? (available - floor_meta * static_cast<float>(meta.size())) / surplus : 0.0f;
        for (auto& m : meta) m.width = floor_meta + std::max(0.0f, m.width - floor_meta) * factor;
    }
    const float flex = std::max(0.0f, total - meta_sum());
    int n = 0;
    if (path_column) {
        const float manual_name = ManualWidthDip(search_dividers[0]) * scale_;
        float name = 0.0f;
        if (manual_name > 0.0f) {
            const float lo = std::min(kDetailsMinNameDip * scale_, flex * 0.5f);
            name = std::clamp(manual_name, lo, std::max(lo, flex - kDetailsMinPathDip * scale_));
        } else {
            name = std::clamp(flex * 0.42f, std::min(min_name, flex * 0.5f), std::max(min_name, flex - min_path));
        }
        name = std::min(name, flex);
        out.kinds[n] = ColumnKind::Name; out.widths[n++] = name;
        out.kinds[n] = ColumnKind::Path; out.widths[n++] = flex - name;
    } else {
        out.kinds[n] = ColumnKind::Name; out.widths[n++] = flex;
    }
    if (out.cloud_width > 0.0f) {
        out.cloud_left = out.left + flex;
        out.kinds[n] = ColumnKind::Cloud; out.widths[n++] = out.cloud_width;
    }
    for (const auto& m : meta) { out.kinds[n] = m.kind; out.widths[n++] = m.width; }
    out.count = n;
    return out;
}

float MainRenderer::ListRowHeightDip(const PaneViewModel& vm, const D2D1_RECT_F& pane_bounds) const {
    const float base = ListRowHeightDip(vm);
    if (vm.view_mode != ViewMode::Details || !vm.HasPathColumn() || vm.content_results) return base;
    return DetailsColumns(pane_bounds, vm).two_line ? std::max(base, kDetailsTwoLineMinRowDip) : base;
}

namespace {
// Which stored slot holds the manual width of a column (-1: flexible column).
int ManualSlot(MainRenderer::ColumnKind kind, bool search_view) {
    using K = MainRenderer::ColumnKind;
    switch (kind) {
    case K::Name: return search_view ? 0 : -1;
    case K::Date: return search_view ? 1 : 0;
    case K::Type: return search_view ? 2 : 1;
    case K::Size: return search_view ? 3 : 2;
    case K::Cloud: return search_view ? 4 : 3;
    default: return -1;
    }
}
}

MainRenderer::ColumnResize MainRenderer::BeginColumnResize(const D2D1_RECT_F& bounds,
    const PaneViewModel& pane, int divider, float x) const {
    const auto columns = DetailsColumns(bounds, pane);
    if (divider < 0 || divider >= columns.count - 1 || scale_ <= 0.0f) return {};
    using Mode = ColumnResize::Mode;
    const auto mode = pane.HasPathColumn() ? Mode::Paths :
        pane.UsesConfiguredColumns() ? Mode::Configured : Mode::Details;
    return {columns, mode, divider, x};
}

void MainRenderer::AutoFitColumnDivider(const D2D1_RECT_F& pane_bounds,
                                        std::array<float, 4>& dividers, bool search_view,
                                        std::array<float, 5>& search_dividers, int divider_index, bool cloud_status) const {
    const DetailsColumnLayout layout = DetailsColumns(pane_bounds, dividers, search_view, search_dividers, cloud_status);
    if (divider_index < 0 || divider_index >= layout.count) return;
    for (int side = divider_index; side <= std::min(divider_index + 1, layout.count - 1); ++side) {
        const int slot = ManualSlot(layout.kinds[static_cast<size_t>(side)], search_view);
        if (slot < 0) continue;
        if (search_view) search_dividers[static_cast<size_t>(slot)] = 0.0f;
        else dividers[static_cast<size_t>(slot)] = 0.0f;
    }
}

namespace {
// Move the shared edge while keeping the adjacent pair's outer edges fixed.
// Flexible name/path widths are implicit; metadata widths are stored in DIP.
template <size_t N>
std::array<float, N> ResizeColumns(const MainRenderer::DetailsColumnLayout& layout,
                                   std::array<float, N> stored, bool search_view,
                                   int divider_index, float cursor_x, float scale) {
    using K = MainRenderer::ColumnKind;
    if (divider_index < 0 || divider_index >= layout.count || scale <= 0.0f) return stored;
    for (float& value : stored) if (value <= 1.0f) value = 0.0f;   // drop legacy ratios
    const K left = layout.kinds[static_cast<size_t>(divider_index)];
    if (divider_index == layout.count - 1) {
        const int slot = ManualSlot(left, search_view);
        if (slot >= 0 && static_cast<size_t>(slot) < N) {
            const float width = layout.widths[static_cast<size_t>(divider_index)] + cursor_x - layout.right;
            stored[static_cast<size_t>(slot)] = std::max(48.0f, width / scale);
        }
        return stored;
    }
    const K right = layout.kinds[static_cast<size_t>(divider_index + 1)];
    const float x0 = divider_index == 0 ? layout.left : layout.DividerX(divider_index - 1);
    const float x1 = layout.DividerX(divider_index);
    const float x2 = x1 + layout.widths[static_cast<size_t>(divider_index + 1)];
    const float min_meta = std::min(48.0f * scale, (x2 - x0) * 0.5f);
    const float min_flex = std::min((left == K::Path ? kDetailsMinPathDip : kDetailsMinNameDip) * scale,
                                   std::max(0.0f, x2 - x0 - min_meta));
    auto put = [&](K kind, float px) {
        const int slot = ManualSlot(kind, search_view);
        if (slot >= 0 && static_cast<size_t>(slot) < N) stored[static_cast<size_t>(slot)] = std::max(px / scale, 1.01f);
    };
    if (left == K::Name && right == K::Path) {
        put(K::Name, std::clamp(cursor_x, x0 + min_flex, std::max(x0 + min_flex, x2 - kDetailsMinPathDip * scale)) - x0);
    } else if (left == K::Name || left == K::Path) {
        // Grow/shrink the metadata column on the right; its right edge is fixed.
        put(right, x2 - std::clamp(cursor_x, x0 + min_flex, x2 - min_meta));
    } else {
        const float edge = std::clamp(cursor_x, x0 + min_meta, std::max(x0 + min_meta, x2 - min_meta));
        put(left, edge - x0);
        put(right, x2 - edge);
    }
    return stored;
}
}

void MainRenderer::ResizeColumn(ColumnResize& drag, float x, ColumnWidths widths) const {
    if (!drag.Active() || x == drag.last_x || scale_ <= 0.0f) return;
    const auto& columns = drag.layout;
    if (drag.mode == ColumnResize::Mode::Configured) {
        const size_t left = static_cast<size_t>(drag.divider);
        const size_t right = left + 1;
        const float x0 = left ? columns.DividerX(drag.divider - 1) : columns.left;
        const float x2 = columns.DividerX(drag.divider + 1);
        const float first = x0 + ConfiguredColumnMinimumWidth(columns.kinds[left]);
        const float last = x2 - ConfiguredColumnMinimumWidth(columns.kinds[right]);
        if (first > last) return;
        const float edge = std::clamp(x, first, last);
        auto& stored = widths.configured.widths;
        if (columns.kinds[left] != ColumnKind::Name)
            stored[static_cast<size_t>(columns.kinds[left])] = std::clamp((edge - x0) / scale_, 24.0f, 4096.0f);
        stored[static_cast<size_t>(columns.kinds[right])] = std::clamp((x2 - edge) / scale_, 24.0f, 4096.0f);
    } else {
        const bool paths = drag.mode == ColumnResize::Mode::Paths;
        // Only a real drag opts out of automatic sizing. Freeze the other measured columns once.
        if (!drag.moved) {
            for (int i = 0; i < columns.count; ++i) {
                const auto kind = columns.kinds[i];
                const int slot = ManualSlot(kind, paths);
                if (slot < 0 || (kind == ColumnKind::Name && !columns.Has(ColumnKind::Path))) continue;
                const float width = columns.widths[i] / scale_;
                if (paths) widths.paths[slot] = width;
                else widths.details[slot] = width;
            }
        }
        if (paths) widths.paths = ResizeColumns(columns, widths.paths, true, drag.divider, x, scale_);
        else widths.details = ResizeColumns(columns, widths.details, false, drag.divider, x, scale_);
    }
    drag.last_x = x;
    drag.moved = true;
}

std::array<float, 4> MainRenderer::ResizeDetailsColumnDivider(
    const D2D1_RECT_F& pane_bounds,
    const std::array<float, 4>& dividers,
    int divider_index, float cursor_x, bool cloud_status) const {
    return ResizeColumns(DetailsColumns(pane_bounds, dividers, false, {}, cloud_status), dividers, false,
                         divider_index, cursor_x, scale_);
}

std::array<float, 5> MainRenderer::ResizeSearchColumnDivider(
    const D2D1_RECT_F& pane_bounds,
    const std::array<float, 5>& dividers,
    int divider_index, float cursor_x, bool cloud_status) const {
    return ResizeColumns(DetailsColumns(pane_bounds, {}, true, dividers, cloud_status), dividers, true,
                         divider_index, cursor_x, scale_);
}

D2D1_RECT_F MainRenderer::NameCellRect(const D2D1_RECT_F& pane_bounds, int view_row, float scroll_y,
                                       float extra_top, ViewMode mode, float scroll_x,
                                       size_t item_count,
                                       const std::array<float, 4>& column_dividers,
                                       bool search_view,
                                       const std::array<float, 5>& search_dividers,
                                       float row_height_px,
                                       const std::vector<DateGroup>* date_groups) const {
    const D2D1_RECT_F list = PaneListRect(pane_bounds, extra_top, mode);
    if (mode != ViewMode::Details) {
        ViewLayout layout(mode, list, item_count, scroll_x, scroll_y, scale_, row_height_dip_);
        return layout.NameRect(view_row);
    }
    ViewLayout layout(mode, list, item_count, scroll_x, scroll_y, scale_,
        row_height_px > 0 ? row_height_px / scale_ : row_height_dip_, date_groups);
    const auto row = layout.ItemRect(view_row);
    const float name_w = DetailsColumns(list, column_dividers, search_view,
                                        search_dividers).widths[0];
    const float name_x = layout.NameRect(view_row).left;
    const float name_avail = name_w - 46.0f * scale_;
    const float inset = 1.0f * scale_;
    return D2D1::RectF(name_x, row.top + inset,
        name_x + std::max(40.0f * scale_, name_avail), row.bottom - inset);
}

bool MainRenderer::PointInItemName(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds,
                                   int source_index, float x, float y) const {
    const D2D1_RECT_F pane_bounds = PaneBodyBounds(vm, full_bounds);
    if (!compositor_ || !compositor_->DwriteFactory() || source_index < 0) return false;
    const int view_index = vm.ViewIndex(source_index);
    if (view_index < 0) return false;

    const ListEntryView& entry = MakeVisibleEntry(vm, static_cast<size_t>(source_index));
    if (entry.name.empty()) return false;
    const auto display_name = DisplayRowName(vm, entry);
    const float extra_top = PaneExtraTop(vm, scale_, pane_bounds.right - pane_bounds.left, compositor_);
    const auto list = PaneListRect(pane_bounds, extra_top, vm.view_mode);
    if (const auto* reflow = ItemReflowFor(vm, list)) {
        if (reflow->HitTest(x, y) != source_index) return false;
    }
    const auto layout = MakeFileLayout(vm, list, vm.scroll_x, vm.scroll_y);
    auto name = layout.NameRect(view_index);
    if (vm.view_mode == ViewMode::Details) {
        const auto actual = DetailsColumns(pane_bounds, vm);
        const auto defaults = DetailsColumns(pane_bounds, vm.details_column_dividers,
                                            vm.HasPathColumn(), vm.search_column_dividers);
        const float default_width = defaults.Width(ColumnKind::Name);
        name.right = name.left + std::max(40.0f * scale_, default_width - 46.0f * scale_) +
            actual.Width(ColumnKind::Name) - default_width;
        name.bottom = std::min(name.bottom, layout.ClippedItemRect(view_index).bottom);
    }
    const bool icon_grid = IsPhotoView(vm.view_mode) || vm.view_mode == ViewMode::ExtraLargeIcons ||
                           vm.view_mode == ViewMode::LargeIcons ||
                           vm.view_mode == ViewMode::MediumIcons;
    float available = std::max(0.0f, name.right - name.left);
    const std::vector<D2D1_COLOR_F>* tag_dots = nullptr;
    const std::vector<int>* tag_indices = vm.tag_catalog
        ? vm.tag_catalog->TagIndicesForPath(entry.path) : nullptr;
    if (!tag_indices && vm.tag_dots) {
        const auto found = vm.tag_dots->find(source_index);
        if (found != vm.tag_dots->end()) tag_dots = &found->second;
    }
    const size_t tag_count = tag_indices ? tag_indices->size() : (tag_dots ? tag_dots->size() : 0);
    const int visible_dots = static_cast<int>(std::min<size_t>(3, tag_count));
    const float diameter = 8.0f * scale_;
    const float tag_gap = 4.0f * scale_;
    const float overlap_w = OverlapTagsWidth(visible_dots, diameter);
    if (overlap_w > 0.0f)
        available = std::max(24.0f * scale_, available - overlap_w - tag_gap);

    const std::wstring fitted = FitFileName(
        compositor_, compositor_->DwriteFactory(), compositor_->FileNameFormat(),
        display_name, available);
    const float text_width = MeasureLayoutText(
        compositor_, compositor_->DwriteFactory(), compositor_->FileNameFormat(), fitted);
    float text_left = name.left;
    if (icon_grid) {
        const float leftover = std::max(0.0f, (name.right - name.left) - text_width - tag_gap);
        const float dots_width = visible_dots > 0 &&
            SpreadTagsWidth(visible_dots, diameter, tag_gap) <= leftover + 0.5f
            ? SpreadTagsWidth(visible_dots, diameter, tag_gap)
            : overlap_w;
        const float group_width = text_width + (dots_width > 0.0f ? tag_gap + dots_width : 0.0f);
        text_left += std::max(0.0f, (name.right - name.left - group_width) * 0.5f);
    }
    const float slop = 2.0f * scale_;
    return x >= text_left - slop && x < text_left + text_width + slop &&
           y >= name.top && y < name.bottom;
}
void MainRenderer::DrawFolderIcon(float x, float y, float size, const Theme& theme) {
    (void)theme;
    if (compositor_ && compositor_->Dc())
        icon_cache_.Draw(compositor_->Dc(), D2D1::RectF(x, y, x + size, y + size),
                         L"", L"", true, FILE_ATTRIBUTE_DIRECTORY);
}

void MainRenderer::DrawFileIcon(float x, float y, float size, const Theme& theme) {
    (void)theme;
    if (compositor_ && compositor_->Dc())
        icon_cache_.Draw(compositor_->Dc(), D2D1::RectF(x, y, x + size, y + size),
                         L"", L"", false, FILE_ATTRIBUTE_NORMAL);
}

void MainRenderer::DrawEntryIcon(const ListEntryView& entry, float x, float y, float size,
                                 const Theme& theme, bool shell_icon_pending) {
    const auto dest = D2D1::RectF(x, y, x + size, y + size);
    if (entry.pc_device) {
        DrawIconText(x, y, size, size, L"\xE8EA", L"MTP", theme.accent_ink, 0.9f);
        return;
    }
    if (!entry.shell_id.empty() && entry.path.starts_with(L"pulse:")) {
        if (compositor_ && compositor_->Dc())
            icon_cache_.Draw(compositor_->Dc(), dest, entry.shell_id, entry.name, entry.is_dir, entry.attrs);
        return;
    }
    if (entry.record_only && compositor_ && compositor_->Dc()) {
        auto* dc = compositor_->Dc();
        MakeBrush(dc, WithAlpha(theme.text_secondary, 0.65f), brTextSecondary_);
        const float pad = size * 0.2f;
        const auto shape = D2D1::RoundedRect(D2D1::RectF(x + pad, y + pad,
            x + size - pad, y + size - pad), size * 0.04f, size * 0.04f);
        dc->DrawRoundedRectangle(shape, brTextSecondary_.get(), std::max(1.0f, size * 0.045f));
        dc->DrawLine({x + size * 0.36f, y + size * 0.5f},
            {x + size * 0.64f, y + size * 0.5f}, brTextSecondary_.get(), std::max(1.0f, size * 0.045f));
        return;
    }
    if (!shell_icon_pending && compositor_ && compositor_->Dc() &&
        icon_cache_.Draw(compositor_->Dc(), dest, entry.path, entry.name, entry.is_dir, entry.attrs)) {
        return;
    }
    if (entry.is_dir) DrawFolderIcon(x, y, size, theme);
    else DrawFileIcon(x, y, size, theme);
}
void MainRenderer::DrawPane(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme) {
    const auto tab_index = static_cast<size_t>(vm.active_tab);
    const void* owner = tab_index < vm.tabs.size() ? vm.tabs[tab_index].identity : nullptr;
    const bool split = vm.pane_slots.size() > 1;
    const bool tab_changed = owner != pane_layout_owner_;
    pane_layout_owner_ = owner;

    // Retain both layouts so opening and collapsing start from the visible frame.
    if (owner && motion_enabled_ && !IsHighContrast() && vm.pane.rename_index < 0) {
        if (tab_changed) {
            const bool layout_switch = pane_layout_surface_.HasCurrent() &&
                (split || pane_layout_surface_.HasCurrent(L"split") || pane_layout_surface_.pending);
            if (layout_switch) {
                // The layout fade already carries the old titles and rows.
                for (auto& surface : pane_title_surfaces_) surface.Reset();
                for (auto& surface : pane_surfaces_) surface.Reset();
            } else {
                pane_layout_surface_.Reset();
            }
        }
        pane_layout_surface_.Paint(compositor_->Dc(), ContentRect(rect.right, rect.bottom),
            split ? L"split" : L"single", true, settings_switch_now_, true, 0.0f, 200.0f,
            [&] { DrawPaneSlots(vm, rect, theme); }, {}, false, SurfaceMotion::Fade,
            reinterpret_cast<uintptr_t>(owner));
        surface_animating_ |= pane_layout_surface_.pending;
    } else {
        pane_layout_surface_.Reset();
        DrawPaneSlots(vm, rect, theme);
    }
}

void MainRenderer::DrawPaneSlots(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme) {
    const auto draw_pane = [&](const PaneViewModel& pane, const D2D1_RECT_F& bounds,
                               int index, bool focused, bool target) {
        if (bounds.right - bounds.left <= 1.0f || bounds.bottom - bounds.top <= 1.0f) return;
        // The pane material stays visible while its title and items change.
        auto* dc = compositor_->Dc();
        const auto pane_fill = UsesNativeMica(vm) ? NativeMicaPaneFill(vm) : vm.dark && !IsHighContrast()
            ? WithAlpha(HexColor(0xFFFFFF), vm.background_image.empty() ? 0.045f : 0.09f)
            : WithAlpha(theme.surface_card, card_alpha_);
        MakeBrush(dc, pane_fill, brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), bounds.left, bounds.top,
            bounds.right - bounds.left, bounds.bottom - bounds.top, theme.radius_control * scale_);
        DrawSinglePane(vm, pane, bounds, index, focused, target, theme);
    };
    if (!vm.pane_slots.empty()) {
        for (int i = 0; i < static_cast<int>(vm.pane_slots.size()); ++i) {
            const auto& slot = vm.pane_slots[static_cast<size_t>(i)];
            draw_pane(slot.pane, slot.rect, i, slot.focused, slot.target);
        }
        const auto card = ComparisonCard(vm, scale_);
        const bool comparing = card.right > card.left;
        if (comparing) {
            const bool contrast = IsHighContrast();
            const bool hot = vm.hover_region == static_cast<int>(HitTestResult::Splitter) || vm.splitter_pressed;
            const float radius = theme.radius_control * scale_;
            const float mid = (card.left + card.right) * 0.5f;
            const float header_y = std::min(card.bottom, card.top + PaneHeaderHeight());
            const float rule_y = std::min(PaneListRect(vm.pane_slots[0].pane, vm.pane_slots[0].rect).top,
                PaneListRect(vm.pane_slots[1].pane, vm.pane_slots[1].rect).top);
            painter_.FillRoundedRect(card, radius, theme.surface_card);
            if (contrast || hot)
                painter_.StrokeRoundedRect(card, radius, contrast ? theme.text : theme.accent_ink, scale_);
            const auto center = fluent::HorizontalAlignment::Center;
            const auto title = card.right - card.left < 68 * scale_ ? L"↔" : l10n::Pick(L"比较", L"Compare");
            painter_.DrawText(title, D2D1::RectF(card.left, card.top, card.right, header_y),
                compositor_->HeaderFormat(), theme.text, center);
            if (rule_y >= header_y + 24 * scale_) {
                for (int side = 0; side < 2; ++side) {
                    const auto half = D2D1::RectF(side ? mid : card.left, header_y, side ? card.right : mid, rule_y);
                    painter_.DrawText(side ? L"→" : L"←", half, compositor_->HeaderFormat(), theme.text_secondary, center);
                }
            }
            painter_.FillRoundedRect(D2D1::RectF(card.left, rule_y - scale_, card.right, rule_y),
                0, contrast ? theme.text : theme.stroke_card);
            for (const auto& mark : ComparisonMarks(*this, vm, card, scale_)) {
                const auto& bounds = mark.bounds;
                const bool different = fs::IsDifference(mark.value);
                const auto color = contrast ? theme.text : different ? theme.accent_ink : theme.text_secondary;
                const auto text = ComparisonLabel(mark.value, false);
                const bool compact = typography::MeasureLine(compositor_,
                    compositor_->SmallFormat(), text) + 3 * scale_ > bounds.right - bounds.left;
                if (different && !contrast)
                    painter_.FillRoundedRect(bounds, 4 * scale_, theme.fill_selected_inactive);
                painter_.DrawText(compact ? ComparisonLabel(mark.value, true) : text,
                    bounds, compositor_->SmallFormat(), color, center);
            }
        }
        for (int i = 0; i < static_cast<int>(vm.splitters.size()); ++i) {
            const auto& sp = vm.splitters[static_cast<size_t>(i)];
            fluent::SplitterSpec spec;
            spec.bounds = sp.hit_rect;
            if (comparing) {
                // The full centre line remains draggable. Keep its grip clear of merged labels.
                if (!ShowsColumnHeader(vm.pane_slots.front().pane.view_mode) ||
                    !ShowsColumnHeader(vm.pane_slots.back().pane.view_mode)) continue;
                spec.bounds.top += PaneHeaderHeight();
                spec.bounds.bottom = std::min(spec.bounds.bottom, spec.bounds.top + ColumnHeaderHeight());
            }
            spec.vertical = sp.vertical;
            spec.state.hovered = vm.hover_region == static_cast<int>(HitTestResult::Splitter) &&
                                 vm.hover_control_index == i;
            spec.state.pressed = vm.splitter_pressed && spec.state.hovered;
            painter_.DrawSplitter(spec);
        }
        return;
    }
    draw_pane(vm.pane, ContentRect(rect.right, rect.bottom), 0, true, false);
}
void MainRenderer::DrawPaneEmptyState(const WindowViewModel& vm, const PaneViewModel& pane,
                                      const D2D1_RECT_F& bounds, int pane_index,
                                      const Theme& theme) {
    if (pane.is_changes) {
        const std::wstring& message = !pane.change_empty_text.empty() ? pane.change_empty_text :
            pulse::l10n::Get(pulse::l10n::StringId::NoMatches);
        ComPtr<IDWriteTextLayout> explanation;
        const float width = std::max(1.0f, bounds.right - bounds.left - 32 * scale_);
        if (SUCCEEDED(typography::CreateTextLayout(compositor_->DwriteFactory(), message.c_str(),
            static_cast<UINT32>(message.size()), compositor_->TextFormat(), width, 10000 * scale_, &explanation))) {
            explanation->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
            explanation->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            explanation->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            DWRITE_TEXT_METRICS metrics{};
            explanation->GetMetrics(&metrics);
            MakeBrush(compositor_->Dc(), theme.text_secondary, brTextSecondary_);
            compositor_->DrawTextLayout({bounds.left + 16 * scale_,
                bounds.top + std::max(0.0f, (bounds.bottom - bounds.top - metrics.height) * 0.5f)},
                explanation.get(), brTextSecondary_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
        return;
    }
    if (pane.listing_failed || !pane.filter_text.empty() || pane.differences_only) {
        const bool failed = pane.listing_failed;
        const PaneEmptyLayout layout = failed ? MakeListingFailureLayout(bounds, scale_) :
            MakePaneEmptyLayout(bounds, scale_, true);
        if (failed) {
            if (layout.art.right > layout.art.left &&
                (IsHighContrast() || !DrawNoSelectionSvg(layout.art, theme.bg.r > 0.5f ? 0.68f : 1.0f)))
                DrawIconText(layout.art.left, layout.art.top, layout.art.right - layout.art.left,
                    layout.art.bottom - layout.art.top, L"\xE783", L"!", theme.text_secondary, 2.6f);
        } else {
            const int resource_id = pane.filter_error.empty() ? IDR_NO_FILTER_RESULTS_SVG : IDR_INVALID_FILTER_SVG;
            if (!IsHighContrast() && EnsureFluentSvg(resource_id, true)) {
                auto* svg = fluent_svgs_.at(resource_id).get();
                ComPtr<ID2D1SvgElement> root;
                svg->GetRoot(&root);
                if (root.get()) root->SetAttributeValue(L"opacity", theme.bg.r > 0.5f ? 0.68f : 1.0f);
                const float width = std::min(layout.art.right - layout.art.left,
                    (layout.art.bottom - layout.art.top) * 320.0f / 240.0f);
                const float height = width * 240.0f / 320.0f;
                const float left = (layout.art.left + layout.art.right - width) * 0.5f;
                const float top = (layout.art.top + layout.art.bottom - height) * 0.5f;
                svg->SetViewportSize(D2D1::SizeF(320.0f, 240.0f));
                D2D1_MATRIX_3X2_F previous{};
                empty_state_svg_dc_->GetTransform(&previous);
                empty_state_svg_dc_->SetTransform(D2D1::Matrix3x2F::Scale(width / 320.0f, height / 240.0f) *
                    D2D1::Matrix3x2F::Translation(left, top) * previous);
                empty_state_svg_dc_->DrawSvgDocument(svg);
                empty_state_svg_dc_->SetTransform(previous);
            } else {
                const float icon = 52.0f * scale_;
                DrawIconText((layout.art.left + layout.art.right - icon) * 0.5f,
                    (layout.art.top + layout.art.bottom - icon) * 0.5f, icon, icon,
                    pane.filter_error.empty() ? kIconSearch : L"\xE783", L"!",
                    IsHighContrast() ? theme.text : theme.text_secondary, 1.8f);
            }
        }
        const std::wstring_view title = failed ? ListingFailureTitle(pane) :
            pane.differences_only && pane.filter_text.empty() ? l10n::Get(l10n::StringId::PaneCompareEmpty) :
            l10n::Get(pane.filter_error.empty() ? l10n::StringId::NoMatches : l10n::StringId::ItemFilterInvalid);
        painter_.DrawText(title,
            layout.title, compositor_->HeaderFormat(), theme.text, fluent::HorizontalAlignment::Center);
        if (failed && pane.is_file_system && layout.show_message) {
            const auto path = ListingFailurePath(pane.path, layout.message.right - layout.message.left,
                [&](const std::wstring& text) { return CellTextWidth(text, true); });
            painter_.DrawText(path, layout.message, compositor_->SmallFormat(),
                              theme.text_secondary, fluent::HorizontalAlignment::Center);
        } else if (!failed && layout.show_message && !pane.filter_error.empty()) {
            painter_.DrawText(pane.filter_error, layout.message, compositor_->SmallFormat(),
                              theme.text_secondary, fluent::HorizontalAlignment::Center);
        }
        if (layout.show_action && (failed || !pane.filter_text.empty())) {
            const auto region = failed ? ListingPrimaryAction(pane) : HitTestResult::FilterClear;
            fluent::ButtonSpec action;
            action.bounds = layout.action;
            action.text = failed ? ListingActionLabel(region) : l10n::Get(l10n::StringId::ClearFilter);
            action.state.hovered = IsHovered(vm, region, pane_index);
            painter_.DrawButton(action);
        }
        return;
    }
    if (!pane.is_file_system && !pane.is_recycle) {
        if (pane.is_starred || pane.is_recent) {
            const PaneEmptyLayout layout = MakePaneEmptyLayout(bounds, scale_, false);
            const float svg_opacity = theme.bg.r > 0.5f ? 0.68f : 1.0f;
            if (!DrawCuratedEmptyStateSvg(pane.is_starred, layout.art, svg_opacity)) {
                fluent::EmptyStateSpec fallback;
                fallback.bounds = bounds;
                fallback.glyph = pane.is_starred ? L"\xE735" : L"\xE823";
                fallback.title = pulse::l10n::Get(pane.is_starred
                    ? pulse::l10n::StringId::NoStarred : pulse::l10n::StringId::NoRecent);
                painter_.DrawEmptyState(fallback);
                return;
            }
            const std::wstring title = pulse::l10n::Get(pane.is_starred
                ? pulse::l10n::StringId::NoStarred
                : pane.recent_filter != 0 ? pulse::l10n::StringId::NoFilteredResults
                                          : pulse::l10n::StringId::NoRecent);
            const std::wstring message = pulse::l10n::Get(pane.is_starred
                ? pulse::l10n::StringId::NoStarredMessage
                : pane.recent_filter != 0 ? pulse::l10n::StringId::TryOtherType
                                          : pulse::l10n::StringId::NoRecentMessage);
            painter_.DrawText(title, layout.title, compositor_->HeaderFormat(), theme.text,
                              fluent::HorizontalAlignment::Center);
            if (layout.show_message) {
                painter_.DrawText(message, layout.message, compositor_->SmallFormat(),
                                  theme.text_secondary,
                                  fluent::HorizontalAlignment::Center);
            }
            return;
        }
        // Virtual / non-filesystem panes: document illustration from
        // assets/no-selection-state.svg (same style as other empty states).
        const PaneEmptyLayout layout =
            MakePaneEmptyLayout(bounds, scale_, false, 320.0f / 240.0f);
        const float svg_opacity = theme.bg.r > 0.5f ? 0.68f : 1.0f;
        if (!DrawNoSelectionSvg(layout.art, svg_opacity)) {
            fluent::EmptyStateSpec fallback;
            fallback.bounds = bounds;
            fallback.glyph = kIconFile;
            fallback.title = pulse::l10n::Get(pulse::l10n::StringId::NoContent);
            painter_.DrawEmptyState(fallback);
            return;
        }
        painter_.DrawText(pulse::l10n::Get(pulse::l10n::StringId::NoContent), layout.title,
                          compositor_->HeaderFormat(), theme.text,
                          fluent::HorizontalAlignment::Center);
        return;
    }

    using I = pulse::l10n::StringId;
    const PaneEmptyLayout layout = MakeEmptyFolderLayout(bounds, scale_, pane.can_create && !pane.is_recycle);
    const float svgOpacity = theme.bg.r > 0.5f ? 0.68f : 1.0f;
    if (pane.is_recycle) {
        if (IsHighContrast() || !painter_.DrawSvgResource(
                IDR_RECYCLE_EMPTY_SVG, layout.art, nullptr, D2D1::SizeF(512, 360), svgOpacity)) {
            const float icon = std::min(72.0f * scale_, layout.art.bottom - layout.art.top);
            DrawIconText((layout.art.left + layout.art.right - icon) * 0.5f,
                (layout.art.top + layout.art.bottom - icon) * 0.5f, icon, icon,
                L"\xE75C", L"", IsHighContrast() ? theme.text : theme.text_secondary, 2.6f);
        }
    } else if (!DrawEmptyStateSvg(layout.art, svgOpacity)) {
        const float icon = std::min(72.0f * scale_, layout.art.bottom - layout.art.top);
        DrawFolderIcon((layout.art.left + layout.art.right - icon) * 0.5f,
                       (layout.art.top + layout.art.bottom - icon) * 0.5f, icon, theme);
    }
    painter_.DrawText(pulse::l10n::Get(pane.is_recycle ? I::RecycleEmpty : I::FolderEmpty), layout.title,
                      compositor_->HeaderFormat(), theme.text,
                      fluent::HorizontalAlignment::Center);
    if (layout.show_message) {
        painter_.DrawText(pulse::l10n::Get(pane.is_recycle ? I::RecycleEmptyMessage : I::FolderEmptyMessage), layout.message,
                          compositor_->SmallFormat(), theme.text_secondary,
                          fluent::HorizontalAlignment::Center);
    }
    if (layout.show_action) {
        auto label = l10n::Get(I::NewFolder);
        if (!label.ends_with(L"…")) label += L"…";
        fluent::SplitButtonSpec action{layout.action, label, L"\xE710"};
        const bool hovered = vm.hover_control_index == pane_index;
        action.primary_state.hovered = hovered && vm.hover_region == HitTestResult::PaneEmptyNewFolder;
        action.menu_state.hovered = hovered && vm.hover_region == HitTestResult::PaneEmptyNewMenu;
        painter_.DrawSplitButton(action);
    }
}

MainRenderer::DetailsColumnLayout MainRenderer::DrawFileColumnHeader(
    const PaneViewModel& pane, const D2D1_RECT_F& bounds, const Theme& theme, std::wstring_view header_key,
    int pane_index, bool divider_active, bool resizing, int hover_divider) {
    auto* dc = compositor_->Dc();
    const float x = bounds.left, y = bounds.top, w = bounds.right - bounds.left;
    // Re-set the brush: earlier drawing (tray deck pills, toolbar) may
    // have left a different color on this shared member.
    MakeBrush(dc, theme.fill_input, brFillInput_);
    FillRect(dc, brFillInput_.get(), x, y, w, column_header_height_);
    FillRect(dc, brStrokeDivider_.get(), x, y + column_header_height_ - 1, w, 1);
    const DetailsColumnLayout columns = DetailsColumns(bounds, pane);
    if (pane_index >= 0 && pane_index < static_cast<int>(painted_columns_.size())) {
        uint32_t mask = columns.two_line ? (1u << 31) : 0u;
        for (int col = 0; col < columns.count; ++col)
            mask |= 1u << static_cast<uint32_t>(columns.kinds[static_cast<size_t>(col)]);
        painted_columns_[static_cast<size_t>(pane_index)] = mask;
    }
    float cx = columns.left;
    auto drawCol = [&](const std::wstring& label, SortColumn col, float cw, bool right = false) {
        const int priority = pane.curated_order ? 0 : pane.secondary_sort.Priority(pane.sort_column, col);
        const bool active = priority != 0;
        const bool numbered = active && !pane.secondary_sort.Levels().empty();
        MakeBrush(dc, active ? theme.accent_ink : theme.text, brText_);
        IDWriteTextFormat* fmt = compositor_->HeaderFormat();
        const float textInset = 8.0f * scale_;
        const float contentLeft = cx + textInset;
        const float availableW = std::max(0.0f, cw - textInset * 2.0f);
        const float iconW = active ? std::min(availableW, 12.0f * scale_) : 0.0f;
        const float rankW = numbered && availableW >= iconW + 11.0f * scale_ ? 11.0f * scale_ : 0.0f;
        const float iconGap = active ? std::min(availableW - iconW - rankW, 3.0f * scale_) : 0.0f;
        const float labelAvailable = std::max(0.0f, availableW - iconW - iconGap - rankW);
        const float measuredLabelW = ColumnTextWidth(compositor_, fmt, label);
        const float labelW = std::min(labelAvailable,
                                      measuredLabelW + 4.0f * scale_);
        const float groupW = labelW + iconGap + iconW + rankW;
        const float groupLeft = right
            ? contentLeft + availableW - groupW : contentLeft;
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        if (measuredLabelW > labelAvailable) {
            DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), fmt, brText_.get(), label,
                groupLeft, y, labelW, column_header_height_);
        } else {
            DrawTextRect(dc, fmt, brText_.get(), label, groupLeft, y,
                         labelW, column_header_height_);
        }
        if (active && iconW > 0.0f) {
            const auto direction = priority == 1 ? pane.sort_direction :
                pane.secondary_sort.Levels()[static_cast<size_t>(priority - 2)].direction;
            if (rankW > 0.0f)
                DrawTextRect(dc, compositor_->SmallFormat(), brText_.get(), std::to_wstring(priority),
                    groupLeft + labelW + iconGap + iconW, y, rankW, column_header_height_);
            DrawIconText(groupLeft + labelW + iconGap, y, iconW,
                         column_header_height_,
                         direction == SortDirection::Asc
                             ? kIconChevronUp : kIconChevronDown,
                         direction == SortDirection::Asc ? L"^" : L"v",
                         theme.accent_ink, 0.75f);
        }
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        cx += cw;
    };
    for (int col = 0; col < columns.count; ++col) {
        const float cw = columns.widths[static_cast<size_t>(col)];
        switch (columns.kinds[static_cast<size_t>(col)]) {
        case ColumnKind::Name:
            drawCol(pulse::l10n::Get(pulse::l10n::StringId::ColumnName), SortColumn::Name, cw, false);
            break;
        case ColumnKind::Path:
            drawCol(pulse::l10n::Get(pane.flat_view ? pulse::l10n::StringId::AdvSearchLocation
                                                    : pulse::l10n::StringId::ColumnPath), SortColumn::Path, cw, false);
            break;
        case ColumnKind::Date:
            drawCol(pane.date_column_label.empty()
                        ? pulse::l10n::Get(pulse::l10n::StringId::ColumnModified)
                        : pane.date_column_label,
                    SortColumn::Mtime, cw, false);
            break;
        case ColumnKind::Type:
            drawCol(pulse::l10n::Get(pulse::l10n::StringId::ColumnType), SortColumn::Type, cw, false);
            break;
        case ColumnKind::Size:
            drawCol(pulse::l10n::Get(pulse::l10n::StringId::ColumnSize), SortColumn::Size, cw, true);
            break;
        case ColumnKind::Cloud:
        case ColumnKind::Dimensions:
        case ColumnKind::Bitrate:
        case ColumnKind::SampleRate:
        case ColumnKind::Duration:
        case ColumnKind::DateTaken: {
            const auto kind = columns.kinds[static_cast<size_t>(col)];
            auto* format = compositor_->HeaderFormat();
            const auto alignment = format->GetTextAlignment();
            if (kind == ColumnKind::Cloud) format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            MakeBrush(dc, theme.text, brText_);
            DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(),
                format, brText_.get(), DetailsColumnLabel(kind),
                cx + 8.0f * scale_, y, cw - 16.0f * scale_, column_header_height_);
            if (kind == ColumnKind::Cloud) format->SetTextAlignment(alignment);
            cx += cw;
            break;
        }
        }
    }
    MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
    const int active_divider = divider_active ? std::clamp(hover_divider, 0, std::max(0, columns.count - 2)) : -1;
    for (int divider = 0; divider < columns.count - 1; ++divider) {
        const float dividerX = columns.DividerX(divider);
        FillRect(dc, brStrokeDivider_.get(),
                 dividerX, y + 7.0f * scale_,
                 std::max(1.0f, scale_),
                 column_header_height_ - 14.0f * scale_);
        const bool hot = active_divider == divider;
        const float hover = HoverOpacity(std::wstring(header_key) + L"divider:" +
            std::to_wstring(static_cast<int>(columns.kinds[divider])), hot);
        const float highlight = hot && resizing ? 1.0f : hover;
        if (highlight > 0.0f) {
            MakeBrush(dc, WithAlpha(theme.accent, theme.accent.a * highlight), brFillHover_);
            FillRect(dc, brFillHover_.get(), dividerX - scale_, y + 4.0f * scale_,
                     2.0f * scale_, column_header_height_ - 8.0f * scale_);
        }
    }
    return columns;
}

void MainRenderer::DrawSinglePane(const WindowViewModel& vm, const PaneViewModel& pane,
                                  const D2D1_RECT_F& pane_rect, int pane_index, bool focused, bool target,
                                  const Theme& theme) {
    painted_name_pane_ = static_cast<size_t>(std::clamp(pane_index, 0, 7));
    painting_pane_ = std::clamp(pane_index, 0, 7);
    if (pane.is_home) {
        painted_name_truncation_[painted_name_pane_].clear();
        item_reflow_surfaces_[painting_pane_].Reset();
        view_mode_transitions_[painting_pane_].Reset();
        pane_title_surfaces_[painting_pane_].Reset();
        auto& surface = pane_surfaces_[painting_pane_];
        surface.Paint(compositor_->Dc(), pane_rect, L"pulse:home", true,
            settings_switch_now_, motion_enabled_ && !IsHighContrast(),
            kFolderNavigationTravelDip * scale_, kFolderNavigationDurationMs, [&] {
                DrawHome(vm, pane, pane_rect, pane_index, theme);
            }, {}, false, pane.navigation_motion, pane.navigation_owner, pane.navigation_revision);
        surface_animating_ |= surface.pending;
        D2D1_RECT_F track{}, thumb{};
        float max_scroll = 0;
        if (PaneScrollbarGeometry(pane, pane_rect, track, thumb, max_scroll))
            painter_.FillRoundedRect(D2D1::RectF(thumb.left + 4 * scale_, thumb.top,
                thumb.right - 4 * scale_, thumb.bottom), 3 * scale_, theme.text_secondary);
        return;
    }
    ID2D1DeviceContext* dc = compositor_->Dc();
    // The header spans the whole pane; in the column view everything below
    // it uses the narrowed body (see PaneBodyBounds).
    D2D1_RECT_F bounds = pane_rect;
    float x = bounds.left;
    const float y0 = bounds.top;
    float w = bounds.right - bounds.left;
    const float bottom = bounds.bottom;
    if (w <= 1.0f || bottom - y0 <= 1.0f) return;

    dc->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    const bool high_contrast = IsHighContrast();
    const std::wstring header_key = L"pane-header:" + std::to_wstring(pane_index) + L":" +
        std::to_wstring(pane.navigation_owner) + L":";
    const std::wstring navigation_key = pane.is_query_search ? L"pulse:search" : pane.path;
    const bool navigation_ready = pane.is_query_search || !pane.loading;
    float y = y0;
    const std::wstring& title = pane.header_text;
    const D2D1_RECT_F mediumRc = PaneMediumIconsRect(bounds, pane.filter_expand);
    const D2D1_RECT_F viewRc = PaneViewButtonRect(bounds, pane.filter_expand);
    const D2D1_RECT_F detailsRc = PaneDetailsRect(bounds);
    const D2D1_RECT_F splitRc = PaneSplitButtonRect(bounds);
    if (pane.header_drop) {
        MakeBrush(dc, WithAlpha(theme.accent, 0.18f), brFillHover_);
        FillRoundedRect(dc, brFillHover_.get(), bounds.left + scale_, bounds.top + scale_,
            std::max(0.0f, w - 2.0f * scale_), pane_header_height_ - 2.0f * scale_,
            theme.radius_control * scale_);
    }
    // Focus changes affect controls; navigation affects only the title text.
    const bool split = vm.pane_slots.size() > 1;
    // Keep every view aligned with the Details name-column heading.
    const auto titleRect = PaneHeaderTextRect(bounds);
    const float textLeft = titleRect.left;
    const float textRight = titleRect.right;
    const auto titleBadge = ChangeTitleRect(bounds, textRight, pane_header_height_, pane.title_change_badge, scale_, compositor_, pane.header_text);
    const float textWidth = (titleBadge.right > titleBadge.left ? titleBadge.left - 4 * scale_ : textRight) - textLeft;
    auto& title_surface = pane_title_surfaces_[painting_pane_];
    const auto title_bounds = D2D1::RectF(textLeft, y, textRight, y + pane_header_height_);
    title_surface.Paint(dc, title_bounds, navigation_key, navigation_ready, settings_switch_now_,
        motion_enabled_ && !IsHighContrast(), 16 * scale_, 200, [&] {
            MakeBrush(dc, split && !focused ? theme.text_secondary : theme.text, brText_);
            DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), compositor_->HeaderFormat(), brText_.get(), title,
                textLeft, y, textWidth, pane_header_height_);
            DrawChangeBadge(compositor_, painter_, pane.title_change_badge, titleBadge, theme, scale_);
        }, {}, false, pane.navigation_motion, pane.navigation_owner, pane.navigation_revision);
    surface_animating_ |= title_surface.pending;

    const float controlsOpacity = std::clamp(pane.header_controls_opacity, 0.0f, 1.0f);
    if (controlsOpacity > 0.0f) {
        const bool fading = controlsOpacity < 1.0f;
        if (fading) dc->PushLayer(D2D1::LayerParameters(D2D1::RectF(bounds.left, bounds.top,
            bounds.right, bounds.top + pane_header_height_), nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), controlsOpacity), nullptr);
        auto headerButton = [&](const D2D1_RECT_F& rc, HitTestResult::Region region,
                                PaneHeaderIcon icon, bool active, bool enabled = true) {
            if (rc.right <= rc.left) return;
            const bool hovered = focused && enabled && vm.hover_region == static_cast<int>(region) &&
                                 vm.hover_control_index == pane_index;
            const float hover = HoverOpacity(header_key + L"button:" + std::to_wstring(region), hovered);
            auto fill = active
                ? (high_contrast ? theme.fill_selected : WithAlpha(theme.accent, 0.14f + 0.10f * hover))
                : theme.fill_hover;
            if (!active) fill.a *= hover;
            if (fill.a > 0.0f) {
                MakeBrush(dc, fill, brFillHover_);
                FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top,
                                rc.right - rc.left, rc.bottom - rc.top,
                                theme.radius_control * scale_);
            }
            DrawPaneHeaderIcon(rc, icon, !enabled ? theme.text_disabled
                : high_contrast && fill.a > 0.0f ? theme.text_selected
                : active ? theme.accent_ink : theme.text);
        };
        headerButton(detailsRc, HitTestResult::PaneDetails, PaneHeaderIcon::View,
                     pane.view_mode == ViewMode::Details);
        headerButton(mediumRc, HitTestResult::PaneMediumIcons, PaneHeaderIcon::MediumIcons,
                     pane.view_mode == ViewMode::MediumIcons);
        headerButton(splitRc, HitTestResult::SplitButton, PaneHeaderIcon::Split, false);
        headerButton(viewRc, HitTestResult::PaneViewButton, PaneHeaderIcon::More, false);
        if (fading) dc->PopLayer();
    }
    y += pane_header_height_;

    if (const ColumnStripLayout strip = ColumnStripGeometry(pane, pane_rect); strip.active) {
        DrawColumnStrip(vm, pane, pane_rect, pane_index, theme);
        bounds = strip.body;
        x = bounds.left;
        w = bounds.right - bounds.left;
    }

    const float bannerH = PaneBannerHeight(pane, w, scale_, compositor_);
    if (bannerH > 0.0f) {
        // Wait for a complete text line before revealing the naturally sized
        // contents; clipping a partially opened bar would bisect its glyphs.
        const float bannerOpacity = pane.is_changes ? 1.0f
            : BannerRevealOpacity(pane.banner_expansion, bannerH / scale_);
        const bool bannerFading = bannerOpacity < 1.0f;
        if (bannerFading) dc->PushAxisAlignedClip(D2D1::RectF(x, y, x + w, y + bannerH),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (bannerFading) dc->PushLayer(D2D1::LayerParameters(
            D2D1::RectF(x, y, x + w, y + bannerH), nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), bannerOpacity), nullptr);
        if (pane.is_changes) {
            ComPtr<IDWriteTextLayout> explanation;
            ChangeBannerLayout(pane, w, scale_, compositor_, explanation);
            if (explanation.get()) {
                MakeBrush(dc, theme.text_secondary, brTextSecondary_);
                compositor_->DrawTextLayout({x + 16 * scale_, y + 8 * scale_}, explanation.get(),
                    brTextSecondary_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
        } else {
            fluent::InfoBarSpec bar;
            const float bannerTop = y - (36 * scale_ - bannerH) * 0.5f;
            bar.bounds = D2D1::RectF(x + 8 * scale_, bannerTop, x + w - 8 * scale_, bannerTop + 32 * scale_);
            bar.title = pane.banner_title;
            bar.message = pane.banner_message;
            bar.kind = static_cast<fluent::InfoBarKind>(std::clamp(pane.banner_kind, 0, 3));
            bar.show_close = false;
            const auto recovery = pane.listing_failed ? MakeListingBannerAction(pane,
                PaneListRect(pane, pane_rect), y, bannerH, scale_) : ListingBannerAction{};
            if (recovery.region != HitTestResult::None) {
                FitListingBanner(bar, pane, recovery, scale_, [&](std::wstring_view text) {
                    return typography::MeasureLine(compositor_, compositor_->TextFormat(), text);
                });
                painter_.DrawInfoBar(bar);
                fluent::ButtonSpec action;
                action.bounds = recovery.bounds;
                action.kind = fluent::ButtonKind::Transparent;
                if (recovery.icon_only) {
                    action.icon_only = true;
                    action.glyph = recovery.region == HitTestResult::PaneErrorCopyDetails ? kIconCopy :
                        recovery.region == HitTestResult::PaneErrorGoUp ? kIconUp : kIconRefresh;
                } else action.text = ListingActionLabel(recovery.region);
                action.state.hovered = IsHovered(vm, recovery.region, pane_index);
                painter_.DrawButton(action);
            } else if (pane.is_content_search || !pane.network_search_root.empty()) {
                const auto action_bounds = bar.bounds;
                const float action_width = SearchBannerActionWidth(action_bounds.right - action_bounds.left, scale_, !pane.network_search_root.empty());
                bar.trailing_width = action_width / scale_;
                painter_.DrawInfoBar(bar);
                fluent::ButtonSpec action;
                action.bounds = D2D1::RectF(action_bounds.right - action_width, action_bounds.top, action_bounds.right, action_bounds.bottom);
                action.text = l10n::Get(pane.network_search_root.empty() ? l10n::StringId::ContentManageShort : l10n::StringId::NetworkSearchAdd);
                action.kind = fluent::ButtonKind::Transparent;
                action.state.hovered = IsHovered(vm, pane.network_search_root.empty() ? HitTestResult::ContentIndexManage : HitTestResult::NetworkSearchAdd);
                painter_.DrawButton(action);
            } else painter_.DrawInfoBar(bar);
        }
        if (bannerFading) {
            dc->PopLayer();
            dc->PopAxisAlignedClip();
        }
        y += bannerH;
    }
    if (pane.is_recent) {
        D2D1_RECT_F track = RecentFilterRect(bounds, pane_header_height_ + bannerH, scale_, 0);
        track.right = RecentFilterRect(bounds, pane_header_height_ + bannerH, scale_, 2).right;
        painter_.DrawSegmentedTrack(track);
        static constexpr pulse::l10n::StringId labels[] = {
            pulse::l10n::StringId::FilterAll, pulse::l10n::StringId::FilterFolders,
            pulse::l10n::StringId::FilterFiles,
        };
        for (int i = 0; i < 3; ++i) {
            fluent::SegmentedItemSpec segment;
            segment.bounds = RecentFilterRect(bounds, pane_header_height_ + bannerH, scale_, i);
            segment.bounds.left += 3.0f * scale_;
            segment.bounds.right -= 3.0f * scale_;
            segment.bounds.top += 3.0f * scale_;
            segment.bounds.bottom -= 3.0f * scale_;
            segment.shared_track = true;
            segment.text = pulse::l10n::Get(labels[i]);
            segment.position = i == 0 ? fluent::SegmentPosition::First
                             : i == 2 ? fluent::SegmentPosition::Last
                                      : fluent::SegmentPosition::Middle;
            segment.state.selected = pane.recent_filter == i;
            segment.state.hovered = IsHovered(vm, HitTestResult::RecentFilter, i) &&
                                    vm.hover_pane_index == pane_index;
            painter_.DrawSegmentedItem(segment);
        }
        const D2D1_RECT_F clear = RecentClearRect(bounds, pane_header_height_ + bannerH, scale_);
        fluent::ControlState clear_state;
        clear_state.enabled = pane.recent_total > 0;
        clear_state.hovered = IsHovered(vm, HitTestResult::RecentClear, pane_index);
        painter_.DrawButton({ clear, {}, kIconDelete,
            fluent::ButtonKind::Transparent, clear_state, true });
        y += kRecentControlsDip * scale_;
    }

    if (pane.is_query_search) {
        const model::AdvancedSearchSpec spec = model::ParseSearchQuery(pane.search_query);
        std::wstring labels[5];
        FillSearchFilterChipLabels(pane.search_query, labels);
        float widths[5]{};
        SearchFilterChipWidthsPx(painter_, scale_, labels, widths);
        for (int i = 0; i < 5; ++i) {
            fluent::ButtonSpec chip;
            chip.bounds = SearchFilterRect(bounds, pane_header_height_ + bannerH, scale_, i, widths);
            chip.text = labels[i];
            chip.kind = fluent::ButtonKind::Toggle;
            chip.drop_down = i < 3;
            chip.state.hovered = IsHovered(vm, HitTestResult::SearchFilter, i) &&
                                 vm.hover_pane_index == pane_index;
            const bool active = (i == 0 && spec.kind != pulse::index::SearchKind::Any) ||
                                (i == 1 && spec.date != model::DatePreset::Any) ||
                                (i == 2 && spec.size != model::SizePreset::Any) ||
                                (i == 3 && !spec.content.empty());
            chip.state.selected = active;
            chip.state.checked = active;
            painter_.DrawButton(chip);
        }
        y += kSearchFiltersDip * scale_;
    }

    if (pane.is_changes) {
        const std::wstring labels[] = { pane.change_time_label, pane.change_type_label, pulse::l10n::Get(pulse::l10n::StringId::ChangeMore) };
        for (int i = 0; i < 3; ++i) {
            if (i == 2 && !pane.change_has_more) continue;
            fluent::ButtonSpec button;
            const float cw = std::max(0.0f, (w - 16 * scale_) / 3);
            button.bounds = D2D1::RectF(x + 8 * scale_ + i * cw, y + 2 * scale_, x + 8 * scale_ + (i + 1) * cw - 4 * scale_, y + 32 * scale_);
            button.text = labels[i];
            painter_.DrawButton(button);
        }
        y += 36 * scale_;
    }
    auto& view_transition = view_mode_transitions_[painting_pane_];
    const bool animate_view = (!pane.file_group_positions || !pane.file_group_positions->animating) &&
        motion_enabled_ && !IsHighContrast() && (pane.is_file_system || pane.is_query_search) &&
        (!pane.loading || pane.search_retaining_results) && !pane.is_recent && !pane.is_changes &&
        pane.rename_index < 0 && !pane.marquee_active && pane.EntryCount() > 0;
    DetailsColumnLayout columns;
    if (ShowsColumnHeader(pane.view_mode)) {
        const bool divider_active =
            (vm.hover_region == static_cast<int>(HitTestResult::ColumnDivider) ||
             vm.column_resize_pressed) && vm.hover_pane_index == pane_index;
        columns = DrawFileColumnHeader(pane, D2D1::RectF(x, y, x + w, bottom), theme, header_key,
            pane_index, divider_active, vm.column_resize_pressed, vm.hover_control_index);
        y += column_header_height_;
    }
    auto& surface = pane_surfaces_[painting_pane_];
    const float rows_top = y;
    const auto rows_viewport = D2D1::RectF(x, rows_top, x + w, bottom);
    dc->PushAxisAlignedClip(rows_viewport, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    surface.Paint(dc, pane_rect, navigation_key, navigation_ready, settings_switch_now_,
        motion_enabled_ && !IsHighContrast(), kFolderNavigationTravelDip * scale_, kFolderNavigationDurationMs, [&] {
            view_transition.Paint(dc, ViewModeTransitionIdentity(pane), pane.view_mode, rows_viewport,
                D2D1::Point2F(pane.scroll_x, pane.scroll_y), pane.view_generation, settings_switch_now_,
                animate_view, pane.view_mode_direct, [&] {
                    y = rows_top;
                    const float listH = bottom - y;
                    dc->PushAxisAlignedClip(rows_viewport, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                    if (view_transition.Pending()) item_reflow_surfaces_[painting_pane_].Reset();
                    const int hover_group = vm.hover_region == HitTestResult::FileGroupHeader && vm.hover_pane_index == pane_index
                        ? vm.hover_control_index : -1;
                    DrawListItems(pane, x, y, w, listH, theme, columns, vm.hover_region, vm.hover_control_index,
                        focused || !split, hover_group);
                    if ((!pane.loading || pane.is_changes) && pane.EntryCount() == 0 && !pane.date_groups &&
                        !item_reflow_surfaces_[painting_pane_].Pending())
                        DrawPaneEmptyState(vm, pane, rows_viewport, pane_index, theme);
                    dc->PopAxisAlignedClip();
                }, pane.view_mode_revision, ViewModeFrameSignature(pane, theme, focused || !split,
                    vm.hover_region, vm.hover_control_index, surface.pending), true, surface.pending);
            RetainViewModeFrame(pane, view_transition);
            surface_animating_ |= view_transition.Pending();
    }, pane.is_file_system || pane.is_query_search ? L"items" :
        std::to_wstring(static_cast<int>(pane.view_mode)), pane.view_mode_direct,
        pane.navigation_motion, pane.navigation_owner, pane.navigation_revision,
        D2D1::Point2F(pane.scroll_x, pane.scroll_y));
    surface_animating_ |= surface.pending;
    dc->PopAxisAlignedClip();
    DrawScrollbar(pane, x, rows_top, w, bottom - rows_top, theme);

    const float radius = theme.radius_control * scale_;
    D2D1_ROUNDED_RECT frame = D2D1::RoundedRect(
        D2D1::RectF(pane_rect.left + 0.5f * scale_, pane_rect.top + 0.5f * scale_,
                    pane_rect.right - 0.5f * scale_, pane_rect.bottom - 0.5f * scale_),
        radius, radius);
    if (split && focused && !IsHighContrast()) {
        const float marker_height = (std::min)(22.0f * scale_, pane_header_height_ - 8.0f * scale_);
        MakeBrush(dc, theme.accent, brAccent_);
        FillRoundedRect(dc, brAccent_.get(), pane_rect.left + 1.5f * scale_,
            pane_rect.top + (pane_header_height_ - marker_height) * 0.5f,
            2.5f * scale_, marker_height, 1.25f * scale_);
    }
    if (target) {
        MakeBrush(dc, WithAlpha(theme.accent, 0.70f), brAccent_);
        if (!dashStroke_.get() && dc) {
            ID2D1Factory* factory = nullptr;
            dc->GetFactory(&factory);
            if (factory) {
                D2D1_STROKE_STYLE_PROPERTIES props{};
                props.dashStyle = D2D1_DASH_STYLE_DASH;
                props.dashCap = D2D1_CAP_STYLE_FLAT;
                factory->CreateStrokeStyle(props, nullptr, 0, &dashStroke_);
                factory->Release();
            }
        }
        dc->DrawRoundedRectangle(frame, brAccent_.get(), 1.5f * scale_, dashStroke_.get());
    } else if (focused && IsHighContrast()) {
        MakeBrush(dc, theme.accent, brAccent_);
        dc->DrawRoundedRectangle(frame, brAccent_.get(), 1.5f * scale_);
    }

    dc->PopAxisAlignedClip();
}

bool MainRenderer::DrawTruncatedName(const std::wstring& name, float x, float y, float w, float h,
                                     const Theme& theme, bool selected, const std::vector<NameMatchRange>& matches,
                                     bool dim_extension) {
    (void)selected;
    if (!compositor_ || !compositor_->Dc() || !compositor_->DwriteFactory() ||
        !compositor_->FileNameFormat() || name.empty() || w <= 1.0f) {
        return !name.empty();
    }
    ID2D1DeviceContext* dc = compositor_->Dc();
    IDWriteFactory2* factory = compositor_->DwriteFactory();
    IDWriteTextFormat* fmt = compositor_->FileNameFormat();
    MakeBrush(dc, theme.text, brText_);

    const auto old_wrap = fmt->GetWordWrapping();
    const auto old_align = fmt->GetTextAlignment();
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);

    const std::wstring shown = FitHighlightedFileName(compositor_, factory, fmt, name, w, matches, scale_);
    const D2D1_RECT_F rc = typography::SnapVerticalBounds(D2D1::RectF(x, y, x + w, y + h));
    const D2D1_POINT_2F origin = D2D1::Point2F(rc.left, rc.top);
    const auto visible_matches = VisibleNameMatchRanges(name, shown, matches);
    // The extension is drawn a step dimmer so the distinguishing stem reads first.
    size_t ext_at = std::wstring::npos;
    if (dim_extension && !IsHighContrast()) {
        const size_t dot = shown.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0 && shown.size() - dot <= 8 &&
            shown.find(L'\u2026', dot) == std::wstring::npos)
            ext_at = dot;
    }
    const D2D1_COLOR_F ext_color = IsHighContrast() ? theme.text : WithAlpha(theme.text,
        theme.text.a * ((theme.bg.r < 0.5f) ? 0.58f : 0.62f));
    // Shape colored filenames in one layout. Splitting at the extension gives
    // each substring its own clipping/ellipsis and loses glyph positioning
    // across the boundary (including the dot's ink and the stem's last glyph).
    // LumaText records both colours together, split at the extension's caret.
    bool drawn = false;
    if (visible_matches.empty() && !IsHighContrast()) {
        drawn = ext_at != std::wstring::npos
            ? compositor_->DrawLumaTextSplit(shown, fmt, rc, brText_->GetColor(),
                  static_cast<std::uint32_t>(ext_at), ext_color, theme.bg)
            : compositor_->DrawLumaText(shown, fmt, rc, brText_->GetColor(), theme.bg,
                  DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    ComPtr<IDWriteTextLayout> highlighted;
    const bool cacheable = !drawn && visible_matches.empty() && ext_at != std::wstring::npos;
    std::wstring layout_key;
    if (cacheable) {
        if (name_layout_format_ != fmt) {
            name_layout_cache_.clear();
            name_layout_order_.clear();
            name_layout_format_ = fmt;
        }
        layout_key = shown + L'\0' + std::to_wstring(std::bit_cast<uint32_t>(w)) + L'x' +
            std::to_wstring(std::bit_cast<uint32_t>(rc.bottom - rc.top));
        if (const auto it = name_layout_cache_.find(layout_key); it != name_layout_cache_.end()) {
            highlighted.p = it->second.get();
            highlighted.p->AddRef();
        }
    }
    if (!drawn && !highlighted.get() && (!visible_matches.empty() || ext_at != std::wstring::npos))
        typography::CreateTextLayout(factory, shown.c_str(), static_cast<UINT32>(shown.size()),
            fmt, w, rc.bottom - rc.top, &highlighted);
    if (highlighted.get()) {
        highlighted->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        highlighted->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
        highlighted->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        if (ext_at != std::wstring::npos) {
            MakeBrush(dc, ext_color, brTextSecondary_);
            highlighted->SetDrawingEffect(brTextSecondary_.get(),
                {static_cast<UINT32>(ext_at), static_cast<UINT32>(shown.size() - ext_at)});
        }
        if (cacheable && !name_layout_cache_.contains(layout_key)) {
            name_layout_order_.push_back(layout_key);
            ComPtr<IDWriteTextLayout> cached;
            cached.p = highlighted.get();
            cached.p->AddRef();
            name_layout_cache_.emplace(layout_key, std::move(cached));
            if (name_layout_order_.size() > 384) {
                name_layout_cache_.erase(name_layout_order_.front());
                name_layout_order_.pop_front();
            }
        }
        DrawNameHighlightBackground(compositor_, highlighted.get(), origin, rc, visible_matches, theme, scale_);
        compositor_->DrawTextLayout(origin, highlighted.get(), brText_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    } else if (!drawn) {
        dc->DrawText(shown.c_str(), (UINT32)shown.size(), fmt, &rc, brText_.get(),
                     D2D1_DRAW_TEXT_OPTIONS_CLIP, typography::MeasuringMode());
    }

    fmt->SetWordWrapping(old_wrap);
    fmt->SetTextAlignment(old_align);
    return shown != name;
}

bool MainRenderer::DrawCenteredIconName(const std::wstring& name, const D2D1_RECT_F& bounds,
                                        const D2D1_COLOR_F& color, const Theme& theme, const std::vector<NameMatchRange>& matches) {
    if (!compositor_ || !compositor_->Dc() || !compositor_->DwriteFactory() || name.empty()) return !name.empty();
    const D2D1_RECT_F text_bounds = typography::SnapVerticalBounds(bounds);
    const float width = std::max(1.0f, text_bounds.right - text_bounds.left);
    const float height = std::max(1.0f, text_bounds.bottom - text_bounds.top);
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(typography::CreateTextLayout(compositor_->DwriteFactory(),
            name.c_str(), static_cast<UINT32>(name.size()), compositor_->FileNameFormat(),
            width, height, &layout)) || !layout.get()) {
        return true;
    }
    layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    // The format already trims characters; measure the complete wrapped name first.
    DWRITE_TRIMMING untrimmed_options{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
    layout->SetTrimming(&untrimmed_options, nullptr);
    DWRITE_TEXT_METRICS untrimmed{};
    layout->GetMetrics(&untrimmed);
    const bool truncated = untrimmed.height > height + 0.5f ||
                           untrimmed.widthIncludingTrailingWhitespace > width + 0.5f;
    DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    ComPtr<IDWriteInlineObject> ellipsis;
    compositor_->DwriteFactory()->CreateEllipsisTrimmingSign(layout.get(), &ellipsis);
    layout->SetTrimming(&trimming, ellipsis.get());
    DrawNameHighlightBackground(compositor_, layout.get(), {text_bounds.left, text_bounds.top}, text_bounds, matches, theme, scale_);
    MakeBrush(compositor_->Dc(), color, brText_);
    compositor_->DrawTextLayout(D2D1::Point2F(text_bounds.left, text_bounds.top), layout.get(),
                                      brText_.get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    return truncated;
}
D2D1_RECT_F MainRenderer::RenameFieldRect(const PaneViewModel& vm, const D2D1_RECT_F& list,
                                          int source_index) {
    // The frame and hosted EDIT share the entire available name area.
    if (!compositor_ || !compositor_->DwriteFactory() || source_index < 0) return {};
    const int view = vm.ViewIndex(source_index);
    if (view < 0) return {};
    const auto layout = MakeFileLayout(vm, list, vm.scroll_x, vm.scroll_y);
    const D2D1_RECT_F nameRc = layout.NameRect(view);
    const float nameX = std::max(list.left, nameRc.left);
    const float textY = nameRc.top;
    const float textH = std::max(1.0f, nameRc.bottom - nameRc.top);
    const float nameColRight = vm.view_mode == ViewMode::Details
        ? DetailsColumns(list, vm).DividerX(0) - margin_
        : nameRc.right;
    const float field_w = std::max(0.0f, std::min(list.right, nameColRight) - nameX);
    const float field_h = std::max(22.0f * scale_, std::min(textH, 30.0f * scale_));
    const float bottom = vm.file_group_positions && vm.file_group_positions->animating
        ? std::min(textY + field_h, layout.ClippedItemRect(view).bottom) : textY + field_h;
    return D2D1::RectF(nameX, textY, nameX + field_w, std::max(textY, bottom));
}

float MainRenderer::SelectionOpacity(const std::wstring& key, bool selected) {
    auto& track = hover_tracks_[L"selection:" + key];
    track.frame = settings_switch_frame_;
    if (!track.animation.initialized)
        track.animation.Tick(selected, settings_switch_now_, false, 120);
    track.animation.Tick(selected, settings_switch_now_, motion_enabled_ && !IsHighContrast(), 120);
    surface_animating_ |= track.animation.Pending();
    return track.animation.value;
}

D2D1_RECT_F MainRenderer::FileRowsRect(D2D1_RECT_F bounds, ViewMode mode) const {
    if (ShowsColumnHeader(mode)) bounds.top = std::min(bounds.top + column_header_height_, bounds.bottom);
    return bounds;
}

void MainRenderer::DrawEmbeddedFileView(const PaneViewModel& vm, const D2D1_RECT_F& bounds,
                                        const Theme& theme, bool focused, float scrollbar_hover,
                                        int hover_divider, bool resizing,
                                        SurfaceTransition& navigation, const std::wstring& navigation_key,
                                        bool animate, const std::function<void()>& draw_feedback) {
    surface_animating_ = false;
    PruneHoverTracks();
    ++settings_switch_frame_;
    settings_switch_now_ = AnimationTimeMs();
    ThumbnailCache::FrameScope thumbnails(thumbnail_cache_);
    icon_cache_.SetDeviceContext(compositor_->Dc());
    icon_cache_.SetScale(scale_);
    UpdateBrushes(theme);
    text_background_ = theme.bg;
    painter_.BeginFrame(theme, IsHighContrast());
    DetailsColumnLayout columns;
    if (ShowsColumnHeader(vm.view_mode))
        columns = DrawFileColumnHeader(vm, bounds, theme, L"", 0, hover_divider >= 0, resizing, hover_divider);
    const auto rows = FileRowsRect(bounds, vm.view_mode);
    auto* dc = compositor_->Dc();
    dc->PushAxisAlignedClip(rows, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    navigation.Paint(dc, bounds, navigation_key, !vm.loading, settings_switch_now_, animate,
        kFolderNavigationTravelDip * scale_, kFolderNavigationDurationMs, [&] {
            DrawList(vm, rows.left, rows.top, rows.right - rows.left, rows.bottom - rows.top, theme, 0, -1, focused, &columns);
            draw_feedback();
        }, {}, false, vm.navigation_motion, 0, 0, {vm.scroll_x, vm.scroll_y});
    surface_animating_ |= navigation.pending;
    DrawScrollbar(vm, rows.left, rows.top, rows.right - rows.left, rows.bottom - rows.top, theme, scrollbar_hover);
    dc->PopAxisAlignedClip();
}

void MainRenderer::DrawList(const PaneViewModel& vm, float x, float y, float w, float h,
                            const Theme& theme, int hover_region, int hover_control_index,
                            bool pane_focused, const DetailsColumnLayout* columns) {
    auto& transition = view_mode_transitions_[painting_pane_];
    const bool animate = (!vm.file_group_positions || !vm.file_group_positions->animating) &&
        motion_enabled_ && vm.picker_animation_enabled && !IsHighContrast() && (vm.is_file_system || vm.is_query_search) &&
        (!vm.loading || vm.search_retaining_results) && !vm.is_recent && !vm.is_changes &&
        vm.rename_index < 0 && !vm.marquee_active && vm.EntryCount() > 0;
    transition.Paint(compositor_->Dc(), ViewModeTransitionIdentity(vm), vm.view_mode,
        D2D1::RectF(x, y, x + w, y + h), D2D1::Point2F(vm.scroll_x, vm.scroll_y),
        vm.view_generation, settings_switch_now_, animate, vm.view_mode_direct, [&] {
            if (transition.Pending()) item_reflow_surfaces_[painting_pane_].Reset();
            DrawListItems(vm, x, y, w, h, theme,
                columns ? *columns : DetailsColumns(D2D1::RectF(x, y, x + w, y + h), vm),
                hover_region, hover_control_index, pane_focused);
        }, vm.view_mode_revision, ViewModeFrameSignature(vm, theme, pane_focused, hover_region, hover_control_index));
    RetainViewModeFrame(vm, transition);
    surface_animating_ |= transition.Pending();
}

namespace {
class GroupRowLayer {
public:
    GroupRowLayer(ID2D1DeviceContext* dc, const ViewLayout& layout, int row, bool animating) {
        if (!animating) return;
        const float expansion = layout.GroupExpansion(layout.GroupForRow(row));
        if (expansion >= 1.0f) return;
        dc_ = dc;
        dc_->PushLayer(D2D1::LayerParameters(layout.ClippedItemRect(row), nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::Matrix3x2F::Identity(), expansion), nullptr);
    }
    ~GroupRowLayer() { if (dc_) dc_->PopLayer(); }
private:
    ID2D1DeviceContext* dc_ = nullptr;
};
}

void MainRenderer::DrawListItems(const PaneViewModel& vm, float x, float y, float w, float h,
                                const Theme& theme, const DetailsColumnLayout& detailsColumns,
                                int hover_region, int hover_control_index,
                                bool pane_focused, int hover_group) {
    painted_name_truncation_[painted_name_pane_].clear();
    profile::PaintProfileProbe paint_profile;
    profile::PaintProfileProbe list_profile;
    ID2D1DeviceContext* dc = compositor_->Dc();
    auto& reflow = item_reflow_surfaces_[painting_pane_];
    const auto highlight_terms = NameHighlightTerms(vm.filter_text, vm.is_search ? vm.search_query : L" ");
    MakeBrush(dc, theme.fill_hover, brFillHover_);
    MakeBrush(dc, pane_focused ? theme.fill_selected : theme.fill_selected_inactive, brFillSelected_);
    MakeBrush(dc, theme.accent, brAccent_);
    if (vm.loading && !vm.search_retaining_results) {
        reflow.Reset();
        list_hover_layouts_[painting_pane_] = {};
        // Directory enumeration is asynchronous. Leave the list quiet for its
        // brief initial frame instead of presenting it like a search request.
        if (UsesThumbnails(vm.view_mode)) thumbnail_cache_.Warm();
        return;
    }
    const size_t entryCount = vm.GroupedEntryCount();
    const size_t visibleCount = vm.EntryCount();
    const D2D1_RECT_F viewport = D2D1::RectF(x, y, x + w, y + h);
    const auto layout = MakeFileLayout(vm, viewport, vm.scroll_x, vm.scroll_y, true);
    const auto [startIdx, endIdx] = vm.file_group_positions ? std::pair{-1, -1} : layout.VisibleRange();
    const auto [first_group, end_group] = layout.VisibleGroups();
    const bool group_motion = vm.file_group_positions && vm.file_group_positions->animating;
    list_profile.Mark(profile::PaintPhase::ListLayout);
    // One neighboring page supplies old positions for rows crossing the viewport
    // edge. Never retain or materialize an entire large directory for motion.
    const int page = std::max(1, endIdx - startIdx + 1);
    const int motion_first = std::max(0, startIdx - page);
    const int motion_last = std::min(static_cast<int>(entryCount) - 1, endIdx + page);
    const auto first_group_at = [&](int row) {
        return std::lower_bound(vm.date_groups->begin(), vm.date_groups->end(), row,
            [](const DateGroup& group, int first) { return group.first < first; });
    };
    auto& view_transition = view_mode_transitions_[painting_pane_];
    const bool animate_items = !group_motion && !view_transition.Pending() && motion_enabled_ &&
        vm.picker_animation_enabled && !IsHighContrast() &&
        (vm.embedded_picker || vm.is_file_system || vm.is_query_search || vm.is_recycle || fs::IsDevicePath(vm.path)) &&
        (!vm.loading || vm.search_retaining_results) && !vm.is_recent &&
        !vm.is_changes && vm.rename_index < 0 && !vm.marquee_active &&
        motion_last - motion_first < 512;
    const auto motion_context = ItemReflowContext(vm);
    const auto scroll = D2D1::Point2F(vm.scroll_x, vm.scroll_y);
    auto& hover_layout = list_hover_layouts_[painting_pane_];
    const auto previous_viewport = hover_layout.viewport;
    const bool animate_row_hover = hover_layout.context == motion_context &&
        hover_layout.scroll.x == scroll.x && hover_layout.scroll.y == scroll.y &&
        previous_viewport.left == viewport.left && previous_viewport.top == viewport.top &&
        previous_viewport.right == viewport.right && previous_viewport.bottom == viewport.bottom;
    if (!animate_row_hover) hover_layout = {motion_context, viewport, scroll};
    const auto row_hover_opacity = [&](const std::wstring& key, bool hovered, float enter_ms, float exit_ms) {
        // Scrolling moves the rows under a stationary pointer; old highlights must not follow them.
        if (animate_row_hover) return HoverOpacity(key, hovered, enter_ms, exit_ms);
        auto& track = hover_tracks_[key];
        track.frame = settings_switch_frame_;
        track.animation.Tick(hovered, settings_switch_now_, false, enter_ms);
        return track.animation.value;
    };
    const uint64_t revision = vm.content_results ? vm.content_results->Revision() : vm.view_generation;
    const bool revision_changed = !reflow.SameRevision(vm.snapshot.get(), vm.filter_map.get(), visibleCount, revision);
    const bool picker_projection = vm.embedded_picker && revision != 0 &&
        revision == vm.picker_projection_revision && revision_changed;
    const bool followed_viewport = vm.embedded_picker && (picker_projection || reflow.Pending()) &&
        reflow.FollowViewport(motion_context, viewport);
    const bool preserve_scroll = picker_projection || followed_viewport;
    std::vector<int> paint_rows;
    const int paint_first = animate_items ? motion_first : startIdx;
    const int paint_last = animate_items ? motion_last : endIdx;
    if (paint_first >= 0 && paint_last >= paint_first)
        paint_rows.reserve(static_cast<size_t>(paint_last - paint_first + 1));
    for (int i = paint_first; i >= 0 && i <= paint_last; ++i) paint_rows.push_back(i);
    if (vm.file_group_positions) {
        for (size_t group = first_group; group < end_group; ++group) {
            const auto [first, end] = layout.VisibleGroupRows(group);
            for (int row = first; row < end; ++row) paint_rows.push_back(row);
        }
    }
    if (animate_items && !vm.file_group_positions && reflow.Matches(motion_context, viewport, scroll, preserve_scroll)) {
        if (revision_changed || followed_viewport)
            reflow.SetRetainedRows(FindRetainedReflowRows(vm, reflow, viewport));
        for (int row : reflow.RetainedRows()) {
            if (row >= 0 && static_cast<size_t>(row) < entryCount &&
                (row < motion_first || row > motion_last) && paint_rows.size() < 512)
                paint_rows.push_back(row);
        }
    } else reflow.SetRetainedRows({});
    std::vector<ItemReflowSlot> motion_slots;
    if (animate_items) {
        motion_slots.reserve(paint_rows.size());
        for (int i : paint_rows) {
            const int source = vm.GroupedSourceIndex(i);
            if (source < 0) continue;
            if (vm.content_results && !vm.content_results->Ready(static_cast<size_t>(source))) continue;
            const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
            const auto& path = ItemReflowPath(vm, static_cast<size_t>(source), entry.path);
            auto key = path + L"\n" + entry.name;
            const auto bounds = layout.ItemRect(i);
            const auto visible = [&](D2D1_RECT_F rc) {
                return rc.right > viewport.left && rc.left < viewport.right &&
                    rc.bottom > viewport.top && rc.top < viewport.bottom;
            };
            const bool icon_rows = IsPhotoView(vm.view_mode) || vm.view_mode == ViewMode::ExtraLargeIcons ||
                vm.view_mode == ViewMode::LargeIcons || vm.view_mode == ViewMode::MediumIcons;
            const bool wrap_rows = icon_rows && visible(bounds) &&
                visible(reflow.BackgroundVisual(key, bounds, 0).bounds);
            const float stripe = vm.view_mode == ViewMode::Details && list_zebra_ &&
                layout.IsStripedRow(i) ? 1.0f : 0.0f;
            motion_slots.push_back({std::move(key), bounds, source, wrap_rows, stripe});
        }
        if (vm.view_mode == ViewMode::Details && vm.date_groups) {
            const auto first = vm.file_group_positions ? vm.date_groups->begin() + first_group : first_group_at(motion_first);
            const auto end = vm.file_group_positions ? vm.date_groups->begin() + end_group : first_group_at(motion_last + 1);
            for (auto it = first; it != end; ++it) {
                const auto& group = *it;
                const auto header = layout.GroupHeaderRect(static_cast<size_t>(it - vm.date_groups->begin()));
                const auto key = L"group:" + std::to_wstring(static_cast<int>(group.mode)) + L":" +
                    std::to_wstring(group.bucket) + L":" + group.label;
                motion_slots.push_back({key, header, -1});
            }
        }
    }
    list_profile.Mark(profile::PaintPhase::ListSlots);
    // Decoding a photo changes both the size and position of its neighbours.
    // A translation from the old grid would paint the new images over one another.
    if (animate_items && IsPhotoView(vm.view_mode) && !revision_changed &&
        reflow.Matches(motion_context, viewport, scroll, preserve_scroll)) {
        const auto& previous = reflow.Slots();
        if (!std::equal(previous.begin(), previous.end(), motion_slots.begin(), motion_slots.end(),
                [](const ItemReflowSlot& a, const ItemReflowSlot& b) {
                    return a.source == b.source && a.bounds.left == b.bounds.left && a.bounds.top == b.bounds.top &&
                        a.bounds.right == b.bounds.right && a.bounds.bottom == b.bounds.bottom;
                })) reflow.Reset();
    }
    reflow.Begin(std::move(motion_slots), motion_context, viewport, settings_switch_now_, animate_items, scroll,
        visibleCount, preserve_scroll);
    reflow.SetRevision(vm.snapshot.get(), vm.filter_map.get(), visibleCount, revision);
    const uint64_t paint_revision = (icon_cache_.ContentRevision() * 1099511628211ull) ^
        thumbnail_cache_.ContentRevision() ^ (vm.tag_catalog ? vm.tag_catalog->TagRevision() : 0);
    reflow.SetPaintRevision(paint_revision);
    if (reflow.Pending()) view_transition.SuppressCapture();
    surface_animating_ |= reflow.Pending();
    list_profile.Mark(profile::PaintPhase::ListMotion);
    const bool detailsView = vm.view_mode == ViewMode::Details;
    const bool iconGrid = IsPhotoView(vm.view_mode) || vm.view_mode == ViewMode::ExtraLargeIcons ||
                          vm.view_mode == ViewMode::LargeIcons ||
                          vm.view_mode == ViewMode::MediumIcons;
    D2D1_COLOR_F zebraColor = theme.text;
    zebraColor.a = (theme.bg.r < 0.5f) ? 0.035f : 0.025f;
    list_profile.Mark(profile::PaintPhase::ListColumns);

    paint_profile.Mark(profile::PaintPhase::ListSetup);
    // The adjacent pages seed future reflows. Once the rows are at rest only
    // the visible range needs presentation, hover keys and column drawing.
    if (detailsView && animate_items && !reflow.Pending() && !vm.file_group_positions && !vm.content_results) {
        std::erase_if(paint_rows, [&](int row) {
            const auto cell = layout.ItemRect(row);
            return cell.bottom < y || cell.top > y + h || cell.right < x || cell.left > x + w;
        });
    }
    // Background shades are sampled independently of cached icons/text. Their
    // target parity belongs to the row within its own group, not to the file.
    if (detailsView && list_zebra_ && !IsHighContrast()) {
        const auto paint_shade = [&](D2D1_RECT_F visual, float presence) {
            auto color = zebraColor;
            color.a *= presence;
            MakeBrush(dc, color, brFillInput_);
            const float inset = 4 * scale_;
            FillRoundedRect(dc, brFillInput_.get(), visual.left + inset, visual.top,
                std::max(0.0f, visual.right - visual.left - 2 * inset),
                std::max(0.0f, visual.bottom - visual.top), theme.radius_control * scale_);
        };
        reflow.PaintRemovedBackgrounds(dc, paint_shade);
        for (int i : paint_rows) {
            if (!reflow.Pending() && !layout.IsStripedRow(i)) continue;
            const int source = vm.GroupedSourceIndex(i);
            if (source < 0 || (vm.content_results && !vm.content_results->Ready(static_cast<size_t>(source)))) continue;
            const auto cell = layout.ItemRect(i);
            const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
            const auto& path = ItemReflowPath(vm, static_cast<size_t>(source), entry.path);
            const auto key = path + L"\n" + entry.name;
            if (animate_items && !reflow.ShouldPaint(key, cell)) continue;
            if (!animate_items && (cell.bottom < y || cell.top > y + h)) continue;
            const auto row_key = std::to_wstring(painting_pane_) + L":" + vm.path + L":" +
                path + L":" + entry.name + L":" + std::to_wstring(source);
            const float selection = SelectionOpacity(row_key, vm.IsRowSelected(source));
            const GroupRowLayer group_clip(dc, layout, i, group_motion);
            reflow.PaintBackground(dc, key, cell, layout.IsStripedRow(i) ? 1.0f : 0.0f,
                [&](D2D1_RECT_F visual, float presence) {
                    paint_shade(visual, presence * (1 - selection));
                });
        }
    }
    reflow.PaintRemovedRows(dc, layout.Metrics().column_major || iconGrid);
    if (entryCount == 0 && !vm.date_groups) return;

    if (detailsView && vm.date_groups) {
        const l10n::StringId bucket_labels[] = {
            l10n::StringId::DateToday, l10n::StringId::DateYesterday,
            l10n::StringId::DateThisWeek, l10n::StringId::DateLastWeek,
            l10n::StringId::DateEarlierThisMonth, l10n::StringId::DateOlder};
        // A header exiting from an earlier position may still be visible during reflow.
        const bool moving_headers = reflow.Pending();
        const size_t first = moving_headers ? 0 : first_group;
        const size_t end = moving_headers ? vm.date_groups->size() : end_group;
        for (size_t index = first; index < end; ++index) {
            const auto& group = (*vm.date_groups)[index];
            const auto header_bounds = layout.GroupHeaderRect(index);
            const float top = header_bounds.top;
            if (!moving_headers && (header_bounds.bottom < y || top > y + h)) continue;
            const auto key = L"group:" + std::to_wstring(static_cast<int>(group.mode)) + L":" +
                std::to_wstring(group.bucket) + L":" + group.label;
            if (moving_headers && !reflow.ShouldPaint(key, header_bounds)) continue;
            reflow.Paint(dc, key, header_bounds, [&] {
            const bool hovered = hover_group >= 0 && static_cast<size_t>(hover_group) == index;
            const bool high_contrast_hover = hovered && IsHighContrast();
            const auto ink = high_contrast_hover ? theme.text_selected : theme.text;
            const auto hover_key = std::to_wstring(painting_pane_) + L":file-" + key;
            const float hover = HoverOpacity(hover_key, hovered);
            if (hover > 0.0f)
                painter_.FillRoundedRect(header_bounds, theme.radius_control * scale_,
                    WithAlpha(theme.fill_hover, theme.fill_hover.a * hover));
            const float middle = (header_bounds.top + header_bounds.bottom) * 0.5f;
            const auto icon = D2D1::RectF(header_bounds.left + 4.0f * scale_, middle - 8.0f * scale_,
                header_bounds.left + 20.0f * scale_, middle + 8.0f * scale_);
            D2D1_MATRIX_3X2_F transform;
            dc->GetTransform(&transform);
            dc->SetTransform(D2D1::Matrix3x2F::Rotation(90.0f * layout.GroupExpansion(index),
                D2D1::Point2F((icon.left + icon.right) * 0.5f, middle)) * transform);
            DrawIconText(icon.left, icon.top, icon.right - icon.left, icon.bottom - icon.top,
                kIconChevronRight, L"", high_contrast_hover ? ink : theme.text_secondary, 1.0f);
            dc->SetTransform(transform);
            wchar_t count[48]{};
            swprintf_s(count, l10n::Get(group.count == 1
                ? l10n::StringId::DateGroupOneFormat
                : l10n::StringId::DateGroupCountFormat).c_str(), group.count);
            const auto label_id = group.mode == GroupMode::DateModified
                ? bucket_labels[std::min<size_t>(group.bucket, 5)]
                : group.bucket == 0 ? l10n::StringId::TypeFolder : l10n::StringId::TypeFile;
            const std::wstring title = (group.label.empty() ? l10n::Get(label_id) : group.label) + L"  " + count;
            const D2D1_RECT_F text = D2D1::RectF(header_bounds.left + 26.0f * scale_,
                top + 5.0f * scale_, header_bounds.right - 8.0f * scale_, header_bounds.bottom - 5.0f * scale_);
            MakeBrush(dc, ink, brText_);
            DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), compositor_->TextFormat(), brText_.get(),
                title, text.left, text.top, std::max(0.0f, text.right - text.left), text.bottom - text.top);
            const float title_width = MeasureTextWidth(compositor_->DwriteFactory(),
                compositor_->TextFormat(), title);
            MakeBrush(dc, high_contrast_hover ? ink : theme.stroke_divider, brStrokeDivider_);
            FillRect(dc, brStrokeDivider_.get(), text.left + title_width + 12.0f * scale_,
                middle - scale_ * 0.5f, std::max(0.0f, text.right - text.left - title_width - 12.0f * scale_), scale_);
            });
        }
    }

    const bool media_columns = detailsView && std::any_of(detailsColumns.kinds.begin(),
        detailsColumns.kinds.begin() + detailsColumns.count,
        [](ColumnKind kind) { return model::IsMediaDetailsColumn(kind); });
    std::optional<ListDateContext> date_context;
    uint32_t prefetch_pixels = 0;
    for (int i : paint_rows) {
        const D2D1_RECT_F cell = layout.ItemRect(i);
        const int src = vm.GroupedSourceIndex(i);
        if (src < 0) continue;
        if(vm.content_results && !vm.content_results->Ready(static_cast<size_t>(src))) {
            vm.content_results->Prefetch(static_cast<size_t>(src));
            MakeBrush(dc,theme.text_secondary,brTextSecondary_);
            DrawTextEndEllipsis(compositor_, theme.bg, dc,compositor_->DwriteFactory(),compositor_->TextFormat(),brTextSecondary_.get(),
                l10n::Get(l10n::StringId::LoadingEllipsis),cell.left+40*scale_,cell.top,
                cell.right-cell.left-40*scale_,cell.bottom-cell.top);
            continue;
        }
        const ListEntryView& e = MakeVisibleEntry(vm, static_cast<size_t>(src));
        const auto& path = ItemReflowPath(vm, static_cast<size_t>(src), e.path);
        const auto motion_key = path + L"\n" + e.name;
        if (animate_items && !reflow.ShouldPaint(motion_key, cell)) continue;
        if (!animate_items && (cell.right < x || cell.left > x + w ||
            cell.bottom < y || cell.top > y + h)) continue;
        const auto row_key = std::to_wstring(painting_pane_) + L":" + vm.path + L":" +
            path + L":" + e.name + L":" + std::to_wstring(src);
        const auto fading = [&](const std::wstring& key) {
            const auto track = hover_tracks_.find(key);
            return track != hover_tracks_.end() && track->second.animation.value > 0;
        };
        const bool cache_row = reflow.Pending() && src != vm.hover_index && !vm.IsRowSelected(src) &&
            src != vm.drop_target_index && !fading(row_key) && !fading(L"selection:" + row_key);
        const GroupRowLayer group_clip(dc, layout, i, group_motion);
        if (reflow.Pending() && UsesThumbnails(vm.view_mode) && !e.record_only) {
            const auto icon = layout.IconRect(i);
            long pixels = std::lround(std::min(std::round(icon.right - icon.left),
                std::round(icon.bottom - icon.top)));
            if (IsPhotoView(vm.view_mode)) pixels = static_cast<long>(PhotoPixels(vm.view_mode, scale_));
            else if (vm.view_mode == ViewMode::ExtraLargeIcons || vm.view_mode == ViewMode::LargeIcons)
                pixels = std::max(256l, pixels);
            else if (vm.view_mode == ViewMode::MediumIcons) pixels = std::max(128l, pixels);
            thumbnail_cache_.RetainThumbnail(e.path, e.attrs,
                static_cast<uint32_t>(std::clamp(pixels, 32l, 512l)), e.modified_value, e.size_value);
        }
        // The target can already be off screen while its old visible position
        // is still moving out; let the viewport clip the composed commands.
        reflow.Paint(dc, motion_key, cell, [&] {
        if (detailsView && vm.cloud_status_column && detailsColumns.cloud_width > 0.0f && !e.record_only) {
            const auto sync = fs::CloudSyncProbe::Instance().Lookup(e.path, e.modified_value);
            const bool problem = sync == fs::CloudSync::Error;
            const bool busy = sync == fs::CloudSync::Syncing;
            const bool online = fs::IsCloudPlaceholder(e.attrs);
            const bool pinned = !online && fs::CloudStateFromAttrs(e.attrs) == fs::CloudState::Pinned;
            const auto color = problem ? HexColor(0xD13438) : busy || online ? theme.accent_ink : HexColor(0x168344);
            const float left = detailsColumns.cloud_left + (detailsColumns.cloud_width - 22.0f * scale_) * 0.5f;
            if (pinned && !problem && !busy) {
                const auto center = D2D1::Point2F(left + 11.0f * scale_, (cell.top + cell.bottom) * 0.5f);
                MakeBrush(dc, color, brAccent_);
                dc->DrawEllipse(D2D1::Ellipse(center, 7.0f * scale_, 7.0f * scale_),
                    brAccent_.get(), 1.25f * scale_);
                dc->DrawLine(D2D1::Point2F(center.x - 3.5f * scale_, center.y),
                    D2D1::Point2F(center.x - 1.0f * scale_, center.y + 2.5f * scale_),
                    brAccent_.get(), 1.5f * scale_);
                dc->DrawLine(D2D1::Point2F(center.x - 1.0f * scale_, center.y + 2.5f * scale_),
                    D2D1::Point2F(center.x + 3.5f * scale_, center.y - 2.5f * scale_),
                    brAccent_.get(), 1.5f * scale_);
            } else {
                DrawIconText(left, cell.top, 22.0f * scale_, cell.bottom - cell.top,
                    problem ? L"\xEA39" : busy ? L"\xE895" : online ? L"\xE753" : L"\xE73E",
                    problem ? L"!" : busy ? L"~" : online ? L"O" : L"v", color, 0.82f);
            }
        }
        const auto display_name = DisplayRowName(vm, e);

        bool selected = vm.IsRowSelected(src);
        bool hover = (src == vm.hover_index);
        Theme row_theme = theme;
        const bool highlighted = IsHighContrast() && (selected || hover);
        if (highlighted) {
            row_theme.text = row_theme.text_secondary = row_theme.text_disabled = theme.text_selected;
            row_theme.icon_folder = row_theme.icon_file = row_theme.accent = row_theme.accent_ink = theme.text_selected;
        }
        const float hover_opacity = row_hover_opacity(row_key, hover, 180.0f, 180.0f);
        const float selection_opacity = SelectionOpacity(row_key, selected);
        const bool cut = e.record_only || (vm.cut_names && vm.cut_names->contains(e.name));
        const bool ghosted = (e.attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;

        const float inset = 4.0f * scale_;
        if (hover_opacity > 0) {
            auto fill = row_theme.fill_hover;
            fill.a *= hover_opacity;
            MakeBrush(dc, fill, brFillHover_);
            FillRoundedRect(dc, brFillHover_.get(), cell.left + inset, cell.top + scale_,
                std::max(0.0f, cell.right - cell.left - inset * 2),
                std::max(0.0f, cell.bottom - cell.top - scale_ * 2),
                row_theme.radius_control * scale_);
        }
        if (selection_opacity > 0) {
            const D2D1_RECT_F sel = D2D1::RectF(
                cell.left + inset, cell.top + scale_,
                cell.right - inset, cell.bottom - scale_);
            if (selection_opacity < 1)
                dc->PushLayer(D2D1::LayerParameters1(sel, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::IdentityMatrix(), selection_opacity), nullptr);
            FillRoundedRect(dc, brFillSelected_.get(), sel.left, sel.top,
                std::max(0.0f, sel.right - sel.left),
                std::max(0.0f, sel.bottom - sel.top),
                row_theme.radius_control * scale_);
            if (pane_focused && (detailsView || vm.view_mode == ViewMode::List)) {
                MakeBrush(dc, row_theme.accent, brAccent_);
                fluent::FillLeadingSelectionIndicator(dc, brAccent_.get(), sel, scale_);
            } else if (iconGrid) {
                const float indicator_w = std::min(48.0f * scale_,
                    std::max(0.0f, sel.right - sel.left - 16.0f * scale_));
                MakeBrush(dc, pane_focused ? row_theme.accent : WithAlpha(row_theme.accent, 0.55f), brAccent_);
                FillRoundedRect(dc, brAccent_.get(), (sel.left + sel.right - indicator_w) * 0.5f,
                    sel.bottom - 5.0f * scale_, indicator_w, 3.0f * scale_, 1.5f * scale_);
                MakeBrush(dc, row_theme.accent, brAccent_);
            }
            if (selection_opacity < 1) dc->PopLayer();
        }
        if (src == vm.drop_target_index) {
            D2D1_RECT_F rc = D2D1::RectF(cell.left + inset, cell.top + scale_,
                                         cell.right - inset, cell.bottom - scale_);
            dc->DrawRoundedRectangle(
                D2D1::RoundedRect(rc, row_theme.radius_control * scale_, row_theme.radius_control * scale_),
                brAccent_.get(), 2.0f * scale_);
        }

        D2D1_RECT_F nameRc = layout.NameRect(i);
        const auto changeIt = vm.change_badges.find(src);
        const ChangeBadge* change = changeIt != vm.change_badges.end() && HasChangeBadge(changeIt->second) ? &changeIt->second : nullptr;
        D2D1_RECT_F iconRect = layout.IconRect(i);
        if (change && iconGrid) {
            const float bw = std::min(ChangeBadgeWidth(*change, scale_, compositor_), cell.right - cell.left - 12 * scale_);
            const float bx = (cell.left + cell.right - bw) * 0.5f;
            DrawChangeBadge(compositor_, painter_, *change, D2D1::RectF(bx, cell.top + 2 * scale_, bx + bw, cell.top + 20 * scale_), row_theme, scale_);
            const float icon_inset = std::min(18 * scale_, (iconRect.bottom - iconRect.top) * 0.3f);
            iconRect.top += icon_inset;
            iconRect.left += icon_inset * 0.5f; iconRect.right -= icon_inset * 0.5f;
        }
        const float snappedIconW = std::max(1.0f, std::round(iconRect.right - iconRect.left));
        const float snappedIconH = std::max(1.0f, std::round(iconRect.bottom - iconRect.top));
        iconRect.left = std::round(iconRect.left);
        iconRect.top = std::round(iconRect.top);
        iconRect.right = iconRect.left + snappedIconW;
        iconRect.bottom = iconRect.top + snappedIconH;
        const float renderedIconSize = std::min(snappedIconW, snappedIconH);
        long requestedPixels = std::lround(renderedIconSize);
        if (IsPhotoView(vm.view_mode)) requestedPixels = static_cast<long>(PhotoPixels(vm.view_mode, scale_));
        else if (vm.view_mode == ViewMode::ExtraLargeIcons || vm.view_mode == ViewMode::LargeIcons)
            requestedPixels = std::max(256l, requestedPixels);
        else if (vm.view_mode == ViewMode::MediumIcons)
            requestedPixels = std::max(128l, requestedPixels);
        // A square, unfaded Shell bitmap is the entire icon. Keep complex
        // artwork, fitted images, and thumbnails on the normal drawing path.
        ID2D1Bitmap* shell_icon = nullptr;
        bool shell_icon_pending = false;
        if (view_transition.Capturing() && !UsesThumbnails(vm.view_mode) && !ghosted &&
            !e.pc_device && !e.record_only && e.shell_id.empty() && snappedIconW == snappedIconH) {
            shell_icon = icon_cache_.BitmapFor(e.path, e.name, e.is_dir, e.attrs, renderedIconSize);
            if (shell_icon) {
                const auto extent = shell_icon->GetSize();
                if (extent.width != extent.height) shell_icon = nullptr;
            } else shell_icon_pending = true;
        }
        view_transition.Icon(dc, motion_key, iconRect, src, [&] {
            if (ghosted) dc->PushLayer(D2D1::LayerParameters(iconRect, nullptr,
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 0.55f), nullptr);
            if (UsesThumbnails(vm.view_mode))
                prefetch_pixels = static_cast<uint32_t>(std::clamp(requestedPixels, 32l, 512l));
            const bool drewThumbnail = !e.record_only && UsesThumbnails(vm.view_mode) &&
                thumbnail_cache_.Draw(dc, iconRect, e.path, e.attrs,
                    static_cast<uint32_t>(std::clamp(requestedPixels, 32l, 512l)),
                    vm.view_generation, e.modified_value, e.size_value)
                    == PreviewDrawResult::Bitmap;
            if (!drewThumbnail && IsPhotoView(vm.view_mode)) {
                const float size = std::min(80 * scale_, renderedIconSize);
                DrawEntryIcon(e, iconRect.left + (snappedIconW - size) * 0.5f,
                    iconRect.top + (snappedIconH - size) * 0.5f, size, row_theme, shell_icon_pending);
            } else if (!drewThumbnail)
                DrawEntryIcon(e, iconRect.left, iconRect.top, renderedIconSize, row_theme, shell_icon_pending);
            if (ghosted) dc->PopLayer();
        }, shell_icon);

        float nameX = nameRc.left;
        float textY = nameRc.top;
        float textH = std::max(1.0f, nameRc.bottom - nameRc.top);
        const float dot = 8.0f * scale_;
        const std::vector<D2D1_COLOR_F>* tagDots = nullptr;
        const std::vector<int>* tagIndices = vm.tag_catalog
            ? vm.tag_catalog->TagIndicesForPath(e.path) : nullptr;
        if (!tagIndices && vm.tag_dots) {
            const auto tagIt = vm.tag_dots->find(src);
            if (tagIt != vm.tag_dots->end()) tagDots = &tagIt->second;
        }
        const size_t totalTags = tagIndices ? tagIndices->size() : (tagDots ? tagDots->size() : 0);
        const int tagDotCount = static_cast<int>(std::min<size_t>(3, totalTags));
        const bool readonly_shell = e.path.starts_with(L"pulse:shell-item:") || e.path.starts_with(L"pulse:library:");
        const bool actions_allowed = vm.show_item_actions && detailsView && src != vm.rename_index && !readonly_shell;
        const bool actions_visible = actions_allowed && (hover || (selected && vm.selected_count == 1));
        const bool star_visible = actions_allowed && (actions_visible || e.starred);
        const bool new_tab_visible = actions_allowed && hover && e.is_dir;
        const float star_opacity = row_hover_opacity(row_key + L":star-reveal", star_visible, 180.0f, 160.0f);
        const float new_tab_opacity = row_hover_opacity(row_key + L":new-tab-reveal", new_tab_visible, 180.0f, 160.0f);
        const float more_opacity = row_hover_opacity(row_key + L":more-reveal", actions_visible, 180.0f, 160.0f);
        const float nameColRight = vm.view_mode == ViewMode::Details
            ? detailsColumns.DividerX(0) - margin_
            : nameRc.right;
        const bool showStar = star_visible || star_opacity > 0.0f;
        const bool showNewTab = new_tab_visible || new_tab_opacity > 0.0f;
        const bool showMore = actions_visible || more_opacity > 0.0f;
        const bool rowSnippet = !e.snippet.empty() && vm.view_mode == ViewMode::Details;
        // Narrow search panes show the folder under the name instead of a column.
        const bool rowPathLine = !rowSnippet && detailsView && detailsColumns.two_line;
        DetailsNameLine nameLine = MakeDetailsNameLine(nameRc, cell, scale_, rowSnippet || rowPathLine);
        if (rowSnippet || rowPathLine) {
            textY = nameLine.y;
            textH = nameLine.h;
        }
        const auto name_matches = NameMatchRanges(display_name, highlight_terms);
        if (iconGrid && tagDotCount > 0) {
            const float fullNameW = MeasureLayoutText(
                compositor_, compositor_->DwriteFactory(), compositor_->FileNameFormat(), display_name) +
                HighlightPaddingWidth(display_name, display_name, name_matches, scale_);
            const float nameGap = 4.0f * scale_;
            const float cellW = nameRc.right - nameRc.left;
            const float leftover = std::max(0.0f, cellW - fullNameW - nameGap);
            const float dotsW = SpreadTagsWidth(tagDotCount, dot, nameGap) <= leftover + 0.5f
                ? SpreadTagsWidth(tagDotCount, dot, nameGap)
                : OverlapTagsWidth(tagDotCount, dot);
            const float groupW = std::min(cellW, fullNameW + nameGap + dotsW);
            nameX = nameRc.left + std::max(0.0f, (cellW - groupW) * 0.5f);
            const float lineH = std::min(textH, 24.0f * scale_);
            textY = nameRc.top + (textH - lineH) * 0.5f;
            textH = lineH;
        }
        const float badgeW = change && !iconGrid ? ChangeBadgeWidth(*change, scale_, compositor_) : vm.view_mode == ViewMode::Details && !e.badge.empty()
            ? std::min(108.0f * scale_, painter_.MeasureTagWidth(e.badge)) : 0.0f;
        const NameTrail trail = LayoutNameTrail(
            nameX, textY, textH, nameColRight, cell.top, cell.bottom, scale_,
            display_name, tagDotCount, badgeW, showStar, showNewTab, showMore,
            compositor_, compositor_->DwriteFactory(), compositor_->FileNameFormat(), change != nullptr,
            vm.view_mode == ViewMode::Details ? (e.is_dir ? 3 : 2) : 0, name_matches,
            vm.row_action_mask);
        if (src == vm.rename_index) {
            const D2D1_RECT_F fieldRc = RenameFieldRect(vm, viewport, src);
            fluent::ControlState fieldState{};
            fieldState.focused = true;
            painter_.DrawTextFieldFrame(fieldRc, fieldState);
        } else {
            D2D1_COLOR_F nameColor = !highlighted && (cut || ghosted) ? WithAlpha(row_theme.text, row_theme.text.a * 0.55f) : row_theme.text;
            MakeBrush(dc, nameColor, brText_);
            const std::wstring& truncation_key = e.path.empty() ? e.name : e.path;
            if (iconGrid && tagDotCount == 0) {
                painted_name_truncation_[painted_name_pane_][truncation_key] = DrawCenteredIconName(display_name, nameRc, nameColor, row_theme, name_matches);
            } else {
                Theme name_theme = row_theme;
                name_theme.text = nameColor;
                painted_name_truncation_[painted_name_pane_][truncation_key] = DrawTruncatedName(display_name, trail.name_x, textY, trail.name_w, textH, name_theme, selected, name_matches,
                                  detailsView && !e.is_dir);
            }
            if (change && !iconGrid) DrawChangeBadge(compositor_, painter_, *change, trail.badge, row_theme, scale_);
            if (!change && !e.badge.empty() && trail.badge.right > trail.badge.left) {
                painter_.DrawTag({trail.badge, e.badge, e.badge_color});
            }
            D2D1_COLOR_F halo = row_theme.bg;
            halo.a = 1.0f;
            for (int d = trail.tag_n - 1; d >= 0; --d) {
                D2D1_COLOR_F color{};
                if (tagIndices && d < static_cast<int>(tagIndices->size())) {
                    const int tagIndex = (*tagIndices)[static_cast<size_t>(d)];
                    if (tagIndex >= 0 && tagIndex < static_cast<int>(vm.tag_catalog->tags.size()))
                        color = HexColor(vm.tag_catalog->tags[static_cast<size_t>(tagIndex)].rgb);
                } else if (tagDots) {
                    color = (*tagDots)[static_cast<size_t>(d)];
                }
                const float cx = trail.tag_x0 + trail.tag_r + static_cast<float>(d) * trail.tag_step;
                const float cy = trail.tag_cy;
                MakeBrush(dc, halo, brFillInput_);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy),
                    trail.tag_r + 1.5f * scale_, trail.tag_r + 1.5f * scale_), brFillInput_.get());
                // Dedicated brush: reusing brAccent_ leaked tag color into the
                // next row's selection emphasis strip.
                MakeBrush(dc, color, brTagDot_);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), trail.tag_r, trail.tag_r),
                                brTagDot_.get());
                if (IsHighContrast()) {
                    MakeBrush(dc, row_theme.text, brText_);
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), trail.tag_r, trail.tag_r),
                                    brText_.get(), 1.0f * scale_);
                }
            }
            if (rowSnippet) {
                MakeBrush(dc, row_theme.text_secondary, brTextSecondary_);
                DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), e.snippet,
                    trail.name_x, nameLine.snippet_y, trail.line_w, nameLine.snippet_h);
            } else if (rowPathLine) {
                const float lineW = std::max(0.0f, nameColRight - trail.name_x);
                const auto [head, last] = MiddleEllipsisPath(DetailsRowLocation(vm, e), lineW,
                    [&](const std::wstring& s) { return CellTextWidth(s, true); });
                MakeBrush(dc, row_theme.text_secondary, brTextSecondary_);
                DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                    FitEndEllipsis(head + last, lineW, [&](const std::wstring& s) { return CellTextWidth(s, true); }),
                    trail.name_x, nameLine.snippet_y, lineW, nameLine.snippet_h);
            }
        }

        MakeBrush(dc, cut && !highlighted ? WithAlpha(row_theme.text_secondary, 0.55f) : row_theme.text_secondary, brTextSecondary_);
        if (vm.view_mode == ViewMode::Details) {
            const auto draw_detail_text = [&](std::wstring_view text, float left, float width,
                                              DWRITE_TEXT_ALIGNMENT alignment) {
                // Every metadata column centers in the row, independently of
                // the filename's optional two-line name/snippet layout.
                const auto text_bounds = D2D1::RectF(left, cell.top + scale_, left + width, cell.bottom - scale_);
                if (!IsHighContrast() &&
                    typography::MeasureLine(compositor_, compositor_->TextFormat(), text) <= width &&
                    compositor_->DrawLumaText(
                        text, compositor_->TextFormat(), text_bounds,
                        brTextSecondary_->GetColor(), row_theme.bg, alignment)) {
                    return;
                }
                auto* format = compositor_->TextFormat();
                const auto previous = format->GetTextAlignment();
                const auto previous_paragraph = format->GetParagraphAlignment();
                format->SetTextAlignment(alignment);
                format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                DrawTextEndEllipsis(compositor_, row_theme.bg, dc, compositor_->DwriteFactory(), format, brTextSecondary_.get(),
                    std::wstring(text), left, text_bounds.top, width, text_bounds.bottom - text_bounds.top);
                format->SetTextAlignment(previous);
                format->SetParagraphAlignment(previous_paragraph);
            };
            const float textInset = 8.0f * scale_;
            auto fit = [&](const std::wstring& text, float width) {
                return FitEndEllipsis(text, width, [&](const std::wstring& s) { return CellTextWidth(s); });
            };
            const auto secondary = brTextSecondary_->GetColor();
            std::vector<PreviewProperty> media_properties;
            if (media_columns && !e.is_dir && !e.record_only && HasMediaDetailsExtension(e.path)) {
                thumbnail_cache_.Properties(e.path, e.attrs, vm.view_generation, e.modified_value,
                    e.size_value, media_properties, ThumbnailCache::Consumer::Main, false);
            }
            for (int col = 1; col < detailsColumns.count; ++col) {
                const float colX = detailsColumns.DividerX(col - 1);
                const float colW = detailsColumns.widths[static_cast<size_t>(col)];
                const float left = colX + textInset;
                const float avail = std::max(0.0f, colW - textInset * 2.0f);
                if (avail <= 1.0f) continue;
                switch (detailsColumns.kinds[static_cast<size_t>(col)]) {
                case ColumnKind::Cloud:
                    if (const auto status = vm.GitStatusForRow(e)) {
                        const auto ink = IsHighContrast() ? row_theme.text : GitStatusInk(status, theme.bg.r < 0.5f, secondary);
                        MakeBrush(dc, ink, brTextSecondary_);
                        draw_detail_text(std::wstring_view(&status, 1), left, avail, DWRITE_TEXT_ALIGNMENT_CENTER);
                        MakeBrush(dc, secondary, brTextSecondary_);
                    }
                    break;
                case ColumnKind::Path: {
                    const auto [head, last] = MiddleEllipsisPath(DetailsRowLocation(vm, e), avail,
                        [&](const std::wstring& s) { return CellTextWidth(s); });
                    if (last.empty()) {
                        draw_detail_text(fit(head, avail), left, avail, DWRITE_TEXT_ALIGNMENT_LEADING);
                    } else {
                        const float headW = std::min(avail, CellTextWidth(head));
                        draw_detail_text(head, left, headW + 2.0f * scale_, DWRITE_TEXT_ALIGNMENT_LEADING);
                        MakeBrush(dc, WithAlpha(row_theme.text, cut ? 0.5f : 0.82f), brTextSecondary_);
                        draw_detail_text(fit(last, avail - headW), left + headW, avail - headW,
                                         DWRITE_TEXT_ALIGNMENT_LEADING);
                        MakeBrush(dc, secondary, brTextSecondary_);
                    }
                    break;
                }
                case ColumnKind::Date: {
                    if (list_smart_date_ && e.modified_value && !e.date_text.empty()) {
                        if (!date_context) date_context.emplace();
                        draw_detail_text(fit(SmartListDate(e.modified_value, *date_context), avail),
                            left, avail, DWRITE_TEXT_ALIGNMENT_LEADING);
                    } else {
                        draw_detail_text(fit(e.date_text, avail), left, avail, DWRITE_TEXT_ALIGNMENT_LEADING);
                    }
                    break;
                }
                case ColumnKind::Type: {
                    const bool deleted_change = vm.is_changes &&
                        e.change_deleted;
                    float typeLeft = left;
                    const std::wstring chip = vm.is_changes ? std::wstring() : TypeChipLabel(e.name, e.is_dir);
                    const float chipW = TypeChipWidthDip(chip) * scale_;
                    if (!chip.empty() && chipW < avail * 0.6f && !IsHighContrast()) {
                        const float chipBoxW = chipW - kTypeChipGapDip * scale_;
                        const float chipH = 17.0f * scale_;
                        const float chipTop = std::round((cell.top + cell.bottom - chipH) * 0.5f);
                        // Tonal chip: row_theme-derived ink (hue mixed toward white on dark, toward
                        // black on light) keeps contrast without neon red on dark or muddy
                        // brown on light; a 1 px same-hue edge defines the shape.
                        const bool darkTheme = row_theme.bg.r < 0.5f;
                        const auto mixTo = [](D2D1_COLOR_F c, float target, float k) {
                            c.r += (target - c.r) * k; c.g += (target - c.g) * k; c.b += (target - c.b) * k;
                            return c;
                        };
                        D2D1_COLOR_F ink{}, fill{}, edge{};
                        if (TypeChipIsAux(chip)) {
                            const D2D1_COLOR_F base = darkTheme ? D2D1::ColorF(1.0f, 1.0f, 1.0f) : D2D1::ColorF(0.0f, 0.0f, 0.0f);
                            ink = secondary;
                            fill = WithAlpha(base, darkTheme ? 0.05f : 0.04f);
                            edge = WithAlpha(base, darkTheme ? 0.08f : 0.07f);
                        } else {
                            const D2D1_COLOR_F hue = HexColor(TypeChipRgb(chip));
                            ink = darkTheme ? mixTo(hue, 1.0f, 0.38f) : mixTo(hue, 0.0f, 0.30f);
                            fill = WithAlpha(hue, darkTheme ? 0.15f : 0.09f);
                            edge = WithAlpha(hue, darkTheme ? 0.28f : 0.20f);
                        }
                        const float chipRadius = 4.0f * scale_;
                        MakeBrush(dc, fill, brFillInput_);
                        FillRoundedRect(dc, brFillInput_.get(), left, chipTop, chipBoxW, chipH, chipRadius);
                        MakeBrush(dc, edge, brTagDot_);
                        const D2D1_ROUNDED_RECT chipEdge = D2D1::RoundedRect(
                            D2D1::RectF(left + 0.5f, chipTop + 0.5f, left + chipBoxW - 0.5f, chipTop + chipH - 0.5f),
                            chipRadius - 0.5f, chipRadius - 0.5f);
                        dc->DrawRoundedRectangle(chipEdge, brTagDot_.get(), 1.0f);
                        const auto chipRc = D2D1::RectF(left, chipTop, left + chipBoxW, chipTop + chipH);
                        painter_.DrawText(chip, chipRc, compositor_->SmallFormat(),
                            WithAlpha(ink, ink.a * (cut ? 0.55f : 1.0f)),
                            fluent::HorizontalAlignment::Center, row_theme.bg);
                        typeLeft += chipW;
                    }
                    if (deleted_change) MakeBrush(dc, HexColor(0xC58A38), brTextSecondary_);
                    const float typeAvail = std::max(0.0f, left + avail - typeLeft);
                    draw_detail_text(fit(e.type_text, typeAvail), typeLeft, typeAvail,
                                     DWRITE_TEXT_ALIGNMENT_LEADING);
                    if (deleted_change) MakeBrush(dc, secondary, brTextSecondary_);
                    break;
                }
                case ColumnKind::Dimensions:
                case ColumnKind::Bitrate:
                case ColumnKind::SampleRate:
                case ColumnKind::Duration:
                case ColumnKind::DateTaken: {
                    const auto kind = detailsColumns.kinds[static_cast<size_t>(col)];
                    using Id = l10n::StringId;
                    const auto expected = kind == ColumnKind::Dimensions ? Id::PreviewPropertyDimensions :
                        kind == ColumnKind::Bitrate ? Id::PreviewPropertyBitrate :
                        kind == ColumnKind::SampleRate ? Id::PreviewPropertySampleRate :
                        kind == ColumnKind::Duration ? Id::PreviewPropertyDuration : Id::PreviewPropertyDateTaken;
                    const auto property = std::find_if(media_properties.begin(), media_properties.end(),
                        [&](const auto& item) {
                            return item.id == expected ||
                                (kind == ColumnKind::Dimensions && item.id == Id::PreviewPropertyResolution);
                        });
                    if (property != media_properties.end())
                        draw_detail_text(fit(property->value, avail), left, avail, DWRITE_TEXT_ALIGNMENT_LEADING);
                    break;
                }
                case ColumnKind::Size: {
                    // Number right-aligned, unit in its own sub-column: digits line up.
                    const size_t space = e.size_text.find_last_of(L' ');
                    const float unitW = kSizeUnitDip * scale_;
                    if (space != std::wstring::npos && space > 0 && avail > unitW * 1.8f) {
                        const std::wstring value = e.size_text.substr(0, space);
                        const std::wstring unit = e.size_text.substr(space + 1);
                        draw_detail_text(value, left, avail - unitW, DWRITE_TEXT_ALIGNMENT_TRAILING);
                        MakeBrush(dc, WithAlpha(secondary, secondary.a * 0.72f), brTextSecondary_);
                        draw_detail_text(unit, left + avail - unitW + 4.0f * scale_, unitW - 4.0f * scale_,
                                         DWRITE_TEXT_ALIGNMENT_LEADING);
                        MakeBrush(dc, secondary, brTextSecondary_);
                    } else {
                        draw_detail_text(fit(e.size_text, avail), left, avail, DWRITE_TEXT_ALIGNMENT_TRAILING);
                    }
                    if (list_size_bar_ && !e.is_dir && e.size_value > 0 && !IsHighContrast()) {
                        // Log scale: 1 KB .. 100 GB spans the cell.
                        const double lg = std::log10(static_cast<double>(e.size_value));
                        const float frac = static_cast<float>(std::clamp((lg - 3.0) / 8.0, 0.02, 1.0));
                        const float barH = std::max(1.0f, 2.0f * scale_);
                        const float barY = cell.bottom - 5.0f * scale_;
                        MakeBrush(dc, WithAlpha(row_theme.accent, 0.14f), brFillInput_);
                        FillRoundedRect(dc, brFillInput_.get(), left, barY, avail, barH, barH * 0.5f);
                        MakeBrush(dc, WithAlpha(row_theme.accent, 0.7f), brFillInput_);
                        FillRoundedRect(dc, brFillInput_.get(), left + avail * (1.0f - frac), barY,
                                        avail * frac, barH, barH * 0.5f);
                    }
                    break;
                }
                default:
                    break;
                }
            }
        } else if (vm.view_mode == ViewMode::Tiles || vm.view_mode == ViewMode::Content) {
            bool manual_size = false;
            std::wstring meta = !e.snippet.empty() ? e.snippet : e.type_text;
            if (e.snippet.empty() && !e.size_text.empty())
                meta += (meta.empty() ? L"" : L"  ") + e.size_text;
            if (e.snippet.empty() && vm.view_mode == ViewMode::Content && !e.date_text.empty())
                meta += (meta.empty() ? L"" : L"  ") + e.date_text;
            if (e.is_dir) {
                const auto size = vm.folder_size_labels.find(src);
                if (size != vm.folder_size_labels.end()) {
                    meta = size->second.text;
                    manual_size = size->second.manual;
                }
            }
            if (manual_size) MakeBrush(dc, row_theme.accent_ink, brAccent_);
            DrawTextEndEllipsis(compositor_, row_theme.bg, dc, compositor_->DwriteFactory(), compositor_->SmallFormat(),
                manual_size ? brAccent_.get() : brTextSecondary_.get(), meta,
                nameRc.left, nameRc.top + 25.0f * scale_,
                std::max(0.0f, nameRc.right - nameRc.left), 22.0f * scale_);
        }

        if (iconGrid && e.is_dir && src != vm.rename_index) {
            const auto size = vm.folder_size_labels.find(src);
            if (size != vm.folder_size_labels.end()) {
                const auto bounds = layout.FolderSizeRect(i);
                auto* format = compositor_->SmallFormat();
                const auto alignment = format->GetTextAlignment();
                format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                const bool manual = size->second.manual;
                if (manual) MakeBrush(dc, row_theme.accent_ink, brAccent_);
                DrawTextEndEllipsis(compositor_, row_theme.bg, dc, compositor_->DwriteFactory(), format,
                    manual ? brAccent_.get() : brTextSecondary_.get(), size->second.text,
                    bounds.left, bounds.top, bounds.right - bounds.left, bounds.bottom - bounds.top);
                format->SetTextAlignment(alignment);
            }
        }

        if (trail.show_star || trail.show_new_tab || trail.show_more) {
            const bool starHot = hover_region == static_cast<int>(HitTestResult::RowStar) &&
                                 hover_control_index == src;
            const bool newTabHot = hover_region == static_cast<int>(HitTestResult::RowNewTab) &&
                                   hover_control_index == src;
            const bool moreHot = hover_region == static_cast<int>(HitTestResult::RowMore) &&
                                 hover_control_index == src;
            auto draw_action = [&](const D2D1_RECT_F& rc, const std::wstring& key, bool hot,
                                   float opacity, bool starred, const wchar_t* glyph,
                                   const wchar_t* fallback, D2D1_COLOR_F color, float size) {
                if (rc.right <= rc.left) return;
                const float hot_opacity = HoverOpacity(row_key + key, hot, 150.0f, 180.0f);
                auto fill = starred ? WithAlpha(row_theme.accent, 0.18f + hot_opacity * 0.10f)
                    : WithAlpha(row_theme.fill_selected, row_theme.fill_selected.a * hot_opacity);
                fill.a *= opacity;
                if (fill.a > 0.0f) {
                    MakeBrush(dc, fill, brFillHover_);
                    FillRoundedRect(dc, brFillHover_.get(), rc.left, rc.top,
                        rc.right - rc.left, rc.bottom - rc.top, 5.0f * scale_);
                }
                color.a *= opacity;
                DrawIconText(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                             glyph, fallback, color, size);
            };
            if (trail.show_star) {
                draw_action(trail.star, L":star-hot", starHot, star_opacity, e.starred,
                            e.starred ? L"\xE735" : L"\xE734", L"*",
                            e.starred ? row_theme.accent_ink : row_theme.text_secondary,
                            1.0f);
            }
            if (trail.show_new_tab)
                draw_action(trail.new_tab, L":new-tab-hot", newTabHot, new_tab_opacity, false, L"\xE8A7", L"\x2197",
                            row_theme.text_secondary, 0.9f);
            if (trail.show_more)
                draw_action(trail.more, L":more-hot", moreHot, more_opacity, false, L"\xE712", L"...", row_theme.text_secondary, 0.72f);
        }
        }, cache_row, vm.IsRowSelected(src));
    }
    if (AnimationPixelCacheEnabled()) reflow.FinishFrame(dc);

    if (prefetch_pixels && startIdx >= 0 && endIdx >= startIdx) {
        const int end = std::min(static_cast<int>(entryCount) - 1, endIdx + endIdx - startIdx + 1);
        for (int i = endIdx + 1; i <= end; ++i) {
            const int source = vm.SourceIndex(i);
            if (source < 0 || (vm.content_results && !vm.content_results->Ready(static_cast<size_t>(source)))) continue;
            const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
            if (entry.is_dir || entry.is_reparse || entry.record_only) continue;
            if (!thumbnail_cache_.Prefetch(entry.path, entry.attrs, prefetch_pixels,
                vm.view_generation, entry.modified_value, entry.size_value)) break;
        }
    }

    if (vm.marquee_active) {
        D2D1_RECT_F clip = D2D1::RectF(x, y, x + w, y + h);
        dc->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const D2D1_RECT_F rc = vm.marquee_rect;
        const float mw = rc.right - rc.left;
        const float mh = rc.bottom - rc.top;
        if (mw > 0.0f && mh > 0.0f) {
            MakeBrush(dc, WithAlpha(theme.accent, 0.16f), brAccent_);
            FillRect(dc, brAccent_.get(), rc.left, rc.top, mw, mh);
            MakeBrush(dc, theme.accent, brAccent_);
            dc->DrawRectangle(rc, brAccent_.get(), 1.0f * scale_);
        }
        dc->PopAxisAlignedClip();
    }
    paint_profile.Mark(profile::PaintPhase::ListRows);

}

bool MainRenderer::FileScrollbarGeometry(const ViewLayout& layout, const D2D1_RECT_F& rows,
                                         float offset, D2D1_RECT_F& track, D2D1_RECT_F& thumb) const {
    if (layout.Metrics().column_major) {
        if (layout.MaxScrollX() <= 0.0f) return false;
        const float viewW = std::max(1.0f, rows.right - rows.left);
        const float totalW = layout.ContentWidth();
        const float thumbW = std::max(28.0f * scale_, viewW * (viewW / totalW));
        const float travel = std::max(1.0f, viewW - thumbW);
        const float thumbX = rows.left + (offset / layout.MaxScrollX()) * travel;
        track = D2D1::RectF(rows.left, rows.bottom - 10.0f * scale_, rows.right, rows.bottom);
        thumb = D2D1::RectF(thumbX, rows.bottom - 8.0f * scale_, thumbX + thumbW, rows.bottom - 2.0f * scale_);
        return true;
    }
    const auto sb = ComputeScrollbar(rows.bottom - rows.top, layout.ContentHeight(), offset, layout.Metrics().cell_height);
    if (!sb.valid) return false;
    track = D2D1::RectF(rows.right - 10.0f * scale_, rows.top, rows.right, rows.bottom);
    thumb = D2D1::RectF(track.left, rows.top + sb.thumbY, track.left + 6.0f * scale_, rows.top + sb.thumbY + sb.thumbH);
    return true;
}

void MainRenderer::DrawScrollbar(const PaneViewModel& vm, float x, float y, float w, float h, const Theme& theme,
                                 float hover) {
    if (vm.loading && !vm.search_retaining_results) return;
    const auto rows = D2D1::RectF(x, y, x + w, y + h);
    const auto layout = MakeFileLayout(vm, rows, vm.scroll_x, vm.scroll_y);
    D2D1_RECT_F track{}, thumb{};
    if (FileScrollbarGeometry(layout, rows, layout.Metrics().column_major ? vm.scroll_x : vm.scroll_y, track, thumb)) {
        if (hover > 0.0f) painter_.FillRoundedRect(track, 3.0f * scale_, WithAlpha(theme.fill_hover, theme.fill_hover.a * hover));
        FillRoundedRect(compositor_->Dc(), brScrollbar_.get(), thumb.left, thumb.top,
                        thumb.right - thumb.left, thumb.bottom - thumb.top, 3.0f * scale_);
    }
}
bool MainRenderer::PaneScrollbarGeometry(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds,
                                          D2D1_RECT_F& track, D2D1_RECT_F& thumb, float& max_scroll) const {
    if (vm.is_home) {
        const float height = std::max(0.0f, full_bounds.bottom - full_bounds.top);
        const float content = MakeHomeLayout(vm, full_bounds, scale_).height;
        max_scroll = std::max(0.0f, content - height);
        const auto metrics = ComputeScrollbar(height, content, vm.scroll_y, 100 * scale_);
        if (!metrics.valid) return false;
        track = D2D1::RectF(full_bounds.right - 14 * scale_, full_bounds.top, full_bounds.right, full_bounds.bottom);
        thumb = D2D1::RectF(track.left, track.top + metrics.thumbY, track.right, track.top + metrics.thumbY + metrics.thumbH);
        return true;
    }
    const auto list = PaneListRect(vm, full_bounds);
    const auto layout = MakeFileLayout(vm, list, vm.scroll_x, vm.scroll_y);
    max_scroll = layout.MaxScrollY();
    const auto metrics = ComputeScrollbar(list.bottom - list.top, layout.ContentHeight(),
                                           vm.scroll_y, layout.Metrics().cell_height);
    if (!metrics.valid) return false;
    track = D2D1::RectF(list.right - 14 * scale_, list.top, list.right, list.bottom);
    thumb = D2D1::RectF(track.left, list.top + metrics.thumbY, track.right,
                         list.top + metrics.thumbY + metrics.thumbH);
    return true;
}

ViewLayout MainRenderer::MakePaneLayout(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds) const {
    return MakeFileLayout(vm, PaneListRect(vm, full_bounds), vm.scroll_x, vm.scroll_y);
}

float MainRenderer::MaxScrollForPane(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds) const {
    if (vm.is_home) return std::max(0.0f, MakeHomeLayout(vm, full_bounds, scale_).height - (full_bounds.bottom - full_bounds.top));
    return MakePaneLayout(vm, full_bounds).MaxScrollY();
}

float MainRenderer::MaxScrollXForPane(const PaneViewModel& vm, const D2D1_RECT_F& full_bounds) const {
    return vm.is_home ? 0.0f : MakePaneLayout(vm, full_bounds).MaxScrollX();
}

D2D1_RECT_F MainRenderer::ItemRectInPane(const PaneViewModel& vm,
                                         const D2D1_RECT_F& full_bounds, int view_index) const {
    return MakePaneLayout(vm, full_bounds).ClippedItemRect(view_index);
}

std::pair<int, int> MainRenderer::VisibleRangeInPane(
    const PaneViewModel& vm, const D2D1_RECT_F& full_bounds) const {
    return MakePaneLayout(vm, full_bounds).VisibleRange();
}

static std::wstring SortIdentity(const PaneViewModel& vm) {
    auto key = std::to_wstring(static_cast<int>(vm.sort_column)) + L":" +
        std::to_wstring(static_cast<int>(vm.sort_direction));
    for (const auto& level : vm.secondary_sort.Levels()) {
        key += L"," + std::to_wstring(static_cast<int>(level.column));
        key += level.direction == SortDirection::Desc ? L'd' : L'a';
    }
    return key;
}

std::wstring MainRenderer::ItemReflowContext(const PaneViewModel& vm) {
    if (vm.embedded_picker)
        return vm.path + L"\n" + std::to_wstring(static_cast<int>(vm.view_mode));
    return (vm.is_query_search ? std::wstring(L"pulse:search") : vm.path) + L"\n" +
        std::to_wstring(static_cast<int>(vm.view_mode)) + L":" +
        SortIdentity(vm) + L":" +
        std::to_wstring(static_cast<int>(vm.group_mode)) + L":" +
        std::to_wstring(static_cast<int>(vm.group_direction));
}

const ItemReflowSurface* MainRenderer::ItemReflowFor(const PaneViewModel& vm, D2D1_RECT_F viewport) const {
    if (vm.file_group_positions && vm.file_group_positions->animating) return nullptr;
    const auto context = ItemReflowContext(vm);
    for (const auto& surface : item_reflow_surfaces_)
        if (surface.Pending() && surface.Matches(context, viewport, {vm.scroll_x, vm.scroll_y}) &&
            surface.SameRevision(vm.snapshot.get(), vm.filter_map.get(), vm.EntryCount(),
                vm.content_results ? vm.content_results->Revision() : vm.view_generation))
            return &surface;
    return nullptr;
}

std::wstring MainRenderer::ViewModeTransitionIdentity(const PaneViewModel& vm) const {
    return vm.path + L"\n" + SortIdentity(vm) + L":" +
        std::to_wstring(static_cast<int>(vm.group_mode)) + L":" +
        std::to_wstring(static_cast<int>(vm.group_direction)) + L":" +
        std::to_wstring(reinterpret_cast<uintptr_t>(vm.snapshot.get())) + L":" +
        vm.filter_text + L":" +
        std::to_wstring(vm.EntryCount()) + L":" + std::to_wstring(vm.navigation_owner) + L":" +
        std::to_wstring(vm.navigation_revision) + L":" + std::to_wstring(scale_) + L":" +
        std::to_wstring(vm.content_results ? vm.content_results->Revision() : 0);
}

uint64_t MainRenderer::ViewModeFrameSignature(const PaneViewModel& vm, const Theme& theme, bool focused,
                                             int hover_region, int hover_control_index, bool navigating) const {
    if (std::any_of(hover_tracks_.begin(), hover_tracks_.end(),
            [](const auto& item) { return item.second.animation.Pending(); })) return 0;
    if (std::any_of(control_hover_tracks_.begin(), control_hover_tracks_.end(),
            [](const auto& item) { return item.state.animation.Pending(); })) return 0;
    uint64_t value = 1469598103934665603ull;
    const auto mix = [&](uint64_t part) { value = (value ^ part) * 1099511628211ull; };
    if (navigating) {
        // The outer surface animates the entire list. Replay its existing
        // vector frame only for a stable snapshot with no live cell providers.
        if (!vm.snapshot || !vm.is_file_system || vm.view_mode != ViewMode::Details ||
            vm.loading || vm.listing_failed || vm.projection_loading || vm.HasPathColumn() ||
            vm.date_groups || vm.file_group_positions || vm.content_results ||
            vm.ShowStatusColumn() || !vm.folder_size_labels.empty() || !vm.folder_size_actions.empty() ||
            !vm.change_badges.empty() || std::any_of(vm.details_columns.order.begin(),
                vm.details_columns.order.end(), model::IsMediaDetailsColumn)) return 0;
        mix(vm.show_item_actions);
        mix(reinterpret_cast<uintptr_t>(vm.filter_map.get()));
        mix(reinterpret_cast<uintptr_t>(vm.display_aliases.get()));
        mix(reinterpret_cast<uintptr_t>(vm.tag_dots.get()));
        mix(vm.details_columns.configured);
        for (const auto kind : vm.details_columns.order) mix(static_cast<uint64_t>(kind));
        for (const auto width : vm.details_columns.widths) mix(std::hash<float>{}(width));
        for (const auto width : vm.details_column_dividers) mix(std::hash<float>{}(width));
    }
    mix(vm.selection_revision); mix(vm.view_generation); mix(static_cast<uint64_t>(vm.view_mode));
    mix(static_cast<uint64_t>(vm.selected_index)); mix(static_cast<uint64_t>(vm.selected_count));
    mix(vm.all_selected); mix(static_cast<uint64_t>(vm.hover_index)); mix(static_cast<uint64_t>(vm.drop_target_index));
    mix(vm.row_action_mask); mix(reinterpret_cast<uintptr_t>(vm.cut_names.get())); mix(vm.listing_failed);
    mix(static_cast<uint64_t>(vm.listing_error)); mix(vm.can_go_up);
    mix(icon_cache_.ContentRevision()); mix(thumbnail_cache_.ContentRevision());
    mix(vm.tag_catalog ? vm.tag_catalog->TagRevision() : 0); mix(focused);
    mix(static_cast<uint64_t>(hover_region)); mix(static_cast<uint64_t>(hover_control_index));
    mix(std::hash<float>{}(row_height_dip_)); mix(list_zebra_); mix(list_smart_date_); mix(list_size_bar_);
    for (const auto color : {theme.bg, theme.text, theme.accent}) {
        mix(std::hash<float>{}(color.r)); mix(std::hash<float>{}(color.g));
        mix(std::hash<float>{}(color.b)); mix(std::hash<float>{}(color.a));
    }
    return value ? value : 1;
}

void MainRenderer::RetainViewModeFrame(const PaneViewModel& vm, const ViewModeTransition& transition) {
    if (!transition.ReusedFrame()) return;
    for (auto& [_, track] : hover_tracks_) track.frame = settings_switch_frame_;
    for (auto& control : control_hover_tracks_) control.state.frame = settings_switch_frame_;
    if (!UsesThumbnails(vm.view_mode)) return;
    const size_t source_count = vm.content_results ? vm.content_results->Count() :
        vm.snapshot ? vm.snapshot->size() : vm.entries.size();
    transition.RetainIcons([&](int source, float extent) {
        if (source < 0 || static_cast<size_t>(source) >= source_count) return;
        if (vm.content_results && !vm.content_results->Ready(static_cast<size_t>(source))) return;
        const auto& entry = MakeVisibleEntry(vm, static_cast<size_t>(source));
        long pixels = std::lround(extent);
        pixels = std::max(pixels, vm.view_mode == ViewMode::MediumIcons ? 128l : 256l);
        if (IsPhotoView(vm.view_mode)) pixels = static_cast<long>(PhotoPixels(vm.view_mode, scale_));
        thumbnail_cache_.RetainThumbnail(entry.path, entry.attrs, static_cast<uint32_t>(std::clamp(pixels, 32l, 512l)),
            entry.modified_value, entry.size_value);
    });
}

int MainRenderer::ViewModeIconFromPoint(const PaneViewModel& vm, D2D1_RECT_F viewport, float x, float y) const {
    if (x < viewport.left || x >= viewport.right || y < viewport.top || y >= viewport.bottom ||
        std::none_of(view_mode_transitions_.begin(), view_mode_transitions_.end(),
            [](const ViewModeTransition& transition) { return transition.Pending(); })) return -1;
    const auto identity = ViewModeTransitionIdentity(vm);
    const D2D1_POINT_2F scroll{vm.scroll_x, vm.scroll_y};
    for (const auto& transition : view_mode_transitions_) {
        if (!transition.Matches(identity, vm.view_mode, viewport, scroll, vm.view_generation)) continue;
        const int source = transition.HitTest(x, y);
        if (source >= 0 && vm.ViewIndex(source) >= 0) return source;
    }
    return -1;
}

int MainRenderer::ItemFromPointInPane(const PaneViewModel& vm,
                                      const D2D1_RECT_F& full_bounds,
                                      float x, float y) const {
    const auto list = PaneListRect(vm, full_bounds);
    return FileItemFromPoint(vm, MakeFileLayout(vm, list, vm.scroll_x, vm.scroll_y), list, x, y);
}

int MainRenderer::FileItemFromPoint(const PaneViewModel& vm, const ViewLayout& layout,
                                     const D2D1_RECT_F& list, float x, float y) const {
    if (const int source = ViewModeIconFromPoint(vm, list, x, y); source >= 0) return source;
    if (const auto* reflow = ItemReflowFor(vm, list)) {
        const int source = reflow->HitTest(x, y);
        if (vm.embedded_picker) return vm.ViewIndex(source) >= 0 ? source : -1;
        return source >= 0 && vm.SourceIndex(layout.HitTest(x, y)) == source ? source : -1;
    }
    int idx = layout.HitTest(x, y);
    if (idx < 0) return -1;
    return vm.SourceIndex(idx);
}

D2D1_RECT_F MainRenderer::EmbeddedFileItemRect(const PaneViewModel& vm, const ViewLayout& layout,
                                              const D2D1_RECT_F& rows, int row) const {
    const auto bounds = layout.ItemRect(row);
    if (const auto* reflow = ItemReflowFor(vm, rows)) return reflow->ItemRect(vm.SourceIndex(row), bounds);
    return bounds;
}

} // namespace pulse::ui
