// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once
#include "dialog_text_fit.h"
#include "empty_state_layout.h"
#include "ui_renderer.h"
#include "../common/localization.h"

namespace pulse::ui {

inline std::wstring_view ListingFailureTitle(const PaneViewModel& pane) {
    switch (pane.listing_error) {
    case fs::PathError::Offline: return l10n::Pick(L"网络位置不可用", L"Network unavailable");
    case fs::PathError::AccessDenied: return l10n::Pick(L"无权访问此文件夹", L"Access denied");
    case fs::PathError::Missing: return l10n::Pick(L"找不到此文件夹", L"Folder not found");
    case fs::PathError::Busy: return l10n::Pick(L"系统繁忙", L"System busy");
    default: return l10n::Get(l10n::StringId::CannotOpen);
    }
}

inline HitTestResult::Region ListingPrimaryAction(const PaneViewModel& pane) {
    if (pane.is_file_system) {
        if (pane.listing_error == fs::PathError::Missing && pane.can_go_up)
            return HitTestResult::PaneErrorGoUp;
        if (pane.listing_error == fs::PathError::AccessDenied)
            return HitTestResult::PaneErrorCopyDetails;
    }
    return HitTestResult::PaneEmptyRetry;
}

inline std::wstring_view ListingActionLabel(HitTestResult::Region action) {
    switch (action) {
    case HitTestResult::PaneErrorGoUp: return l10n::Pick(L"返回上级", L"Go up");
    case HitTestResult::PaneErrorCopyDetails: return l10n::Pick(L"复制详情", L"Copy details");
    default: return l10n::Get(l10n::StringId::LockedItemRetry);
    }
}

template <typename Measure>
std::wstring ListingFailurePath(const std::wstring& path, float width, Measure measure) {
    auto fitted = FitPathMiddle(path, width, measure);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos || slash + 1 == path.size()) return fitted;
    const auto leaf = path.substr(slash + 1);
    if (fitted.ends_with(leaf)) return fitted;
    // A long UNC share root can leave only a second ellipsis for the leaf.
    const auto tail = L"…\\" + leaf;
    return measure(tail) <= width ? tail : FitTextEnd(leaf, width, measure);
}

inline PaneEmptyLayout MakeListingFailureLayout(const D2D1_RECT_F& rows, float scale) {
    auto layout = MakePaneEmptyLayout(rows, scale, true);
    if (layout.show_action) return layout;
    // Keep the action before the illustration when a split leaves only a few rows.
    const float height = rows.bottom - rows.top;
    const float width = rows.right - rows.left;
    layout.art = {};
    layout.show_action = height >= 76 * scale && width >= 124 * scale;
    layout.show_message = height >= 100 * scale;
    const float center = (rows.left + rows.right) * 0.5f;
    const float half_width = std::min(71 * scale, width * 0.5f - 8 * scale);
    const float content = (24 + (layout.show_message ? 22 : 0) + (layout.show_action ? 40 : 0)) * scale;
    const float top = rows.top + std::max(0.0f, (height - content) * 0.5f);
    layout.title = D2D1::RectF(rows.left + 4 * scale, top, rows.right - 4 * scale, top + 24 * scale);
    layout.message = D2D1::RectF(layout.title.left, layout.title.bottom + 2 * scale,
        layout.title.right, layout.title.bottom + (layout.show_message ? 22 : 0) * scale);
    layout.action = D2D1::RectF(center - half_width, layout.message.bottom + 8 * scale,
        center + half_width, layout.message.bottom + 40 * scale);
    return layout;
}

struct ListingBannerAction {
    HitTestResult::Region region = HitTestResult::None;
    D2D1_RECT_F bounds{};
    bool primary = false;
    bool icon_only = false;
};

inline ListingBannerAction MakeListingBannerAction(const PaneViewModel& pane,
        const D2D1_RECT_F& rows, float top, float banner_height, float scale) {
    if (!pane.is_file_system || !pane.listing_failed || pane.loading || pane.banner_kind != 3 ||
        banner_height <= 0.0f) return {};
    const bool primary = pane.EntryCount() != 0 || pane.date_groups ||
        !MakeListingFailureLayout(rows, scale).show_action;
    const auto main = ListingPrimaryAction(pane);
    const auto region = primary ? main : main == HitTestResult::PaneEmptyRetry
        ? HitTestResult::PaneErrorCopyDetails : HitTestResult::PaneEmptyRetry;
    const float available = rows.right - rows.left;
    if (available < 124 * scale) return {};
    const float label_width = (region == HitTestResult::PaneErrorCopyDetails ? 108.0f : 80.0f) * scale;
    const bool icon_only = available < label_width + 176 * scale;
    const float width = icon_only ? 32 * scale : label_width;
    const float right = rows.right - 8 * scale;
    const float y = top - (36 * scale - banner_height) * 0.5f;
    return {region, D2D1::RectF(right - width, y, right, y + 32 * scale), primary, icon_only};
}

template <typename Measure>
void FitListingBanner(fluent::InfoBarSpec& bar, const PaneViewModel& pane,
                      const ListingBannerAction& action, float scale, Measure measure) {
    bar.trailing_width = (action.bounds.right - action.bounds.left) / scale;
    const auto fits = [&] {
        const auto text = bar.TextBounds(scale);
        return measure(bar.title) <= text.right - text.left;
    };
    if (pane.snapshot && fs::IsUncPath(pane.path)) {
        bar.title = pane.listing_error == fs::PathError::Offline ?
            l10n::Pick(L"离线缓存（只读）", L"Offline cache (read-only)") :
            l10n::Pick(L"只读缓存", L"Read-only cache");
        if (!fits()) bar.title = l10n::Pick(L"只读", L"Read-only");
    } else if (action.primary) {
        bar.title = ListingFailureTitle(pane);
    }
    if (!fits()) bar.show_icon = false;
}

} // namespace pulse::ui
