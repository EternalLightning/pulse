// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "../common/localization.h"
#include "window_helpers.h"
#include "../ops/operation_conflict.h"
#include <optional>
#include <vector>

namespace pulse::ui {

struct BatchConflictLabels {
    std::wstring title = l10n::Get(l10n::StringId::OpConflictTitle);
    std::wstring instruction = l10n::Get(l10n::StringId::BatchConflictInstruction);
    std::wstring source = l10n::Get(l10n::StringId::BatchConflictSource), destination = l10n::Get(l10n::StringId::OpExisting);
    std::wstring replace = l10n::Get(l10n::StringId::Replace), skip = l10n::Get(l10n::StringId::OpSkipFile), keep_both = l10n::Get(l10n::StringId::OpKeepBoth);
    std::wstring apply_all = l10n::Get(l10n::StringId::BatchConflictApplyAll), confirm = l10n::Get(l10n::StringId::BatchConflictContinue), cancel = l10n::Get(l10n::StringId::Cancel);
    std::wstring folder = l10n::Get(l10n::StringId::TypeFolder), reparse = l10n::Get(l10n::StringId::BatchConflictLink), unknown = l10n::Get(l10n::StringId::BatchConflictUnknown);
};

std::optional<std::vector<ops::ConflictResolution>> ShowBatchFileConflictDialog(
    HWND owner, const ops::ConflictItemInfo& conflict, const BatchConflictLabels& labels,
    bool dark, D2D1_COLOR_F accent);

// Implementation type is shared only with the isolated production-renderer fixture.
class BatchConflictDialog {
    friend struct BatchConflictDialogTestPeer;
public:
    ~BatchConflictDialog();
    std::optional<std::vector<ops::ConflictResolution>> Show(HWND owner,
        const ops::ConflictItemInfo& conflict, const BatchConflictLabels& labels,
        bool dark, D2D1_COLOR_F accent);

private:
    enum class Action { Apply, Select, Confirm, Cancel, Close };
    struct Control {
        D2D1_RECT_F bounds{};
        Action action = Action::Cancel;
        size_t row = 0;
        ops::ConflictChoice choice = ops::ConflictChoice::KeepBoth;
        std::wstring text;
    };
    static LRESULT CALLBACK WndProc(HWND, UINT, WPARAM, LPARAM);
    bool Initialize(HWND owner, const ops::ConflictItemInfo& conflict,
        const BatchConflictLabels& labels, bool dark, D2D1_COLOR_F accent, bool interactive);
    bool Valid() const;
    void Layout();
    D2D1_RECT_F DetailsRect(const D2D1_RECT_F& row) const;
    bool Render(bool present = true);
    void Text(const std::wstring& text, const D2D1_RECT_F& bounds, D2D1_COLOR_F color, bool heading = false);
    void Scroll(float delta, bool smooth = false);
    bool TickScroll(uint64_t now);
    void SetScrollOffset(float value);
    void StopScroll();
    void RefreshMotion();
    void ScrollAt(float y);
    void Focus(int direction);
    int Hit(float x, float y) const;
    void Invoke(int control);
    void Complete(bool accepted);
    std::wstring Metadata(const ops::ConflictRowInfo& row, bool source) const;
    void Destroy();

    HWND owner_ = nullptr, hwnd_ = nullptr;
    Compositor compositor_;
    fluent::Painter painter_;
    ops::ConflictItemInfo conflict_;
    BatchConflictLabels labels_;
    std::vector<ops::ConflictResolution> selections_;
    std::vector<Control> controls_;
    std::vector<D2D1_RECT_F> rows_;
    std::optional<std::vector<ops::ConflictResolution>> result_;
    D2D1_RECT_F viewport_{};
    float scale_ = 1, scroll_ = 0, content_height_ = 0, row_height_ = 0;
    float header_height_ = 0, footer_height_ = 0;
    int hover_ = -1, pressed_ = -1, focus_ = -1;
    bool dark_ = false, backdrop_ = false, done_ = false, owner_disabled_ = false;
    bool dragging_ = false, animations_enabled_ = false, scroll_animating_ = false;
    float scroll_from_ = 0, scroll_target_ = 0;
    uint64_t scroll_started_ = 0;
    D2D1_COLOR_F accent_ = HexColor(0x0078D4);
};

} // namespace pulse::ui
