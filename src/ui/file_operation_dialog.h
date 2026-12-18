// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once

#include "FluentTokens.h"
#include "fluent_components.h"
#include "ui_compositor.h"
#include "content_reveal_animation.h"
#include "binary_transition.h"
#include "edit_frame_scheduler.h"
#include "smooth_scroll.h"
#include "../ops/operation_conflict.h"
#include "../ops/operation_status.h"

#include <deque>
#include <functional>
#include <string>

namespace pulse::ops {
struct DeleteConfirmation;
struct RecoverySnapshot;
}

namespace pulse::ui {

#ifdef PULSE_UI_TEST_HOOKS
inline constexpr UINT kConfirmSnapshotMessage = WM_APP + 0x2B1;
inline constexpr UINT kConfirmInspectMessage = WM_APP + 0x2B2;
inline constexpr UINT kConflictInspectMessage = WM_APP + 0x2B3;
inline constexpr UINT kDialogInspectPixelsMessage = WM_APP + 0x2B4;
struct DialogPixelInspection {
    D2D1_RECT_F bounds{};
    D2D1_COLOR_F expected{};
    size_t matching = 0, samples = 0;
    bool varied = false;
    bool nonblack = false;
};
bool InspectDialogPixels(Compositor& compositor, DialogPixelInspection& inspection);
struct ConflictDialogInspection {
    D2D1_RECT_F close{}, checkbox{}, details{}, cancel{};
    int focus = 0;
    bool expanded = false;
    float title_font_size = 0.0f;
    DWRITE_FONT_WEIGHT title_weight = DWRITE_FONT_WEIGHT_NORMAL;
};
struct ConfirmDialogInspection {
    size_t row_count = 0;
    float scroll = 0.0f;
    float max_scroll = 0.0f;
    D2D1_RECT_F content{};
    D2D1_RECT_F primary{};
    D2D1_RECT_F cancel{};
    D2D1_RECT_F alternate{};
    D2D1_RECT_F close{};
    D2D1_RECT_F checkbox{};
    std::wstring message;
    int focus = 0;
    float title_font_size = 0.0f;
    DWRITE_FONT_WEIGHT title_weight = DWRITE_FONT_WEIGHT_NORMAL;
};
#endif

struct FileOperationCallbacks {
    std::function<void()> cancel;
    std::function<void()> pause;
    std::function<void()> resume;
    std::function<void()> dismiss;
    std::function<void()> refresh_progress;
};

struct FileOperationWindowOptions {
    bool use_summary_title = false;
    bool estimated_bytes = false;
    bool item_progress_known = true;
    bool modal_owner = false;
};

#ifdef PULSE_UI_TEST_HOOKS
struct FileOperationProgressInspection {
    std::wstring title, subtitle, file_line, percent, remaining_label, remaining, time, speed, peak;
    bool show_pause = false;
    bool indeterminate = false;
    D2D1_RECT_F details{}, pause{}, cancel{};
    D2D1_RECT_F title_bounds{}, title_icon{}, close{}, footer{}, failure_text{};
    D2D1_RECT_F speed_plot{};
    float title_font_size = 0.0f;
    DWRITE_FONT_WEIGHT title_weight = DWRITE_FONT_WEIGHT_NORMAL;
};
#endif

class FileOperationWindow {
public:
    FileOperationWindow();
    ~FileOperationWindow();

    bool Create(HWND owner, FileOperationCallbacks callbacks, FileOperationWindowOptions options = {});
    void Destroy();
    void SetTheme(bool dark, D2D1_COLOR_F accent);
    void Update(const ops::OpStatus& status);
    void Show(bool activate = true);
    void Hide();
    bool IsVisible() const;
    HWND Handle() const { return hwnd_; }

private:
#ifdef PULSE_UI_TEST_HOOKS
    friend struct FileOperationFailureProbe;
#endif
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT HandleMessage(UINT message, WPARAM wparam, LPARAM lparam);
    void ApplyWindowTheme();
    void Render(bool present = true);
    void ResizeForDetails(bool preserve_center);
    float DetailBlockHeight() const;
    void ScrollFailureDetails(float delta, bool animate = true);
    void UpdateFailureScrollTimer();
    int HitTestControl(float x, float y) const;
    void ActivateControl(int id);
    bool ControlEnabled(int id) const;
    void RequestClose();
    void RequestCancel();
    void RefreshAnimationSettings();
    bool NeedsAnimationFrame() const;
    void SyncRenderTimer();

    HWND hwnd_ = nullptr;
    HWND owner_ = nullptr;
    Compositor compositor_;
    fluent::Painter painter_;
    FileOperationCallbacks callbacks_;
    FileOperationWindowOptions options_;
#ifdef PULSE_UI_TEST_HOOKS
    FileOperationProgressInspection progress_inspection_;
#endif
    ops::OpStatus status_;
    ContentRevealAnimation completion_reveal_;
    std::deque<double> speed_history_;
    ULONGLONG speed_sample_tick_ = 0;
    bool dark_ = false;
    bool backdrop_enabled_ = false;
    bool detailed_ = false;
    BinaryTransition disclosure_;
    EditFrameScheduler disclosure_frames_;
    void TickDisclosure(bool animate);
    bool positioned_ = false;
    bool cancel_requested_ = false;
    bool animations_enabled_ = false;
    bool render_timer_active_ = false;
    float scale_ = 1.0f;
    float failure_scroll_ = 0.0f;
    float failure_scroll_max_ = 0.0f;
    float failure_viewport_ = 0.0f;
    SmoothScroll failure_scroll_animation_;
    D2D1_COLOR_F accent_ = HexColor(0x0078D4);
    int hover_ = 0;
    int pressed_ = 0;
    int focus_ = 0;
};

struct ConflictDialogResult {
    ops::ConflictChoice choice = ops::ConflictChoice::Cancel;
    bool apply_to_all = false;
};

ConflictDialogResult ShowFileConflictDialog(HWND owner,
                                            const ops::ConflictItemInfo& conflict,
                                            bool dark,
                                            D2D1_COLOR_F accent);

struct ConfirmDialogRow {
    std::wstring text;
    bool is_path = true;
    bool boxed = true;
};

struct ConfirmDialogSpec {
    std::wstring title;
    std::wstring message;
    std::wstring confirm_text;
    std::wstring cancel_text;
    bool danger = false;
    bool cancel_is_default = false;
    // Deletion may expire/cancel while the native modal message loop is open.
    std::function<bool()> still_valid;
    bool fit_to_work_area = false;
    std::wstring checkbox_text;
    bool* checkbox_checked = nullptr; // optional result; changed only on acceptance
    std::wstring alternate_text;
    bool* alternate_selected = nullptr;
    std::vector<ConfirmDialogRow> rows;
    std::wstring note;
    bool hide_cancel = false;
    bool preserve_message = false;
    float max_height_dip = 0.0f;
};

ConfirmDialogSpec BuildLinkConfirmationSpec(const ops::ConflictItemInfo& conflict);

struct LockedItemDialogText {
    std::wstring title;
    std::wstring message; // {name} is replaced with the failed path's leaf
    std::wstring close_hint;
    std::wstring end_hint;
    std::wstring retry;
    std::wstring end_retry;
    std::wstring cancel;
};
enum class LockedItemChoice { Cancel, Retry, EndAndRetry };
LockedItemChoice ShowLockedItemDialog(HWND owner, const ops::OpStatus& status,
    const LockedItemDialogText& text, bool dark, D2D1_COLOR_F accent,
    std::function<bool()> still_valid);

bool ShowRenameLockedDialog(HWND owner, const ops::OpStatus& status, bool dark,
    D2D1_COLOR_F accent, std::function<bool()> still_valid);

ConfirmDialogSpec BuildDeleteConfirmationSpec(const ops::DeleteConfirmation& confirmation);
ConfirmDialogSpec BuildRecoveryConfirmationSpec(const ops::RecoverySnapshot& recovery);
bool ShowConfirmDialog(HWND owner, const ConfirmDialogSpec& spec, bool dark,
                       D2D1_COLOR_F accent);

} // namespace pulse::ui
