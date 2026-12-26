// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#pragma once
#include "surface_motion.h"
#include "ui_compositor.h"
#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace pulse::ui {

inline constexpr float kFolderNavigationTravelDip = 16.0f;
inline constexpr float kFolderNavigationDurationMs = 200.0f;
inline constexpr uint64_t kLoadingSurfaceGraceMs = 120;

// Retain drawing commands rather than copying directory models or GPU pixels.
// Only the previous and current visible surfaces are retained per pane.
class SurfaceTransition {
    friend struct NavigationMotionUiTest;
public:
    bool pending = false;

    bool HasCurrent() const noexcept { return current_.get() != nullptr; }
    bool HasCurrent(std::wstring_view key) const noexcept { return HasCurrent() && key_ == key; }
    std::optional<float> IncomingOffset(const std::wstring& key) const {
        return HasCurrent() && key != key_ ? std::nullopt : incoming_offset_;
    }

    void Reset() {
        current_.reset(); previous_.reset(); key_.clear(); variant_.clear(); pending = false;
        owner_ = revision_ = 0;
        waiting_ = false;
        scroll_ = {};
        incoming_offset_ = 0.0f;
    }

    template<class Draw>
    void Paint(ID2D1DeviceContext* dc, D2D1_RECT_F bounds, const std::wstring& key,
               bool ready, uint64_t now, bool animate, float distance, float duration, Draw draw,
               std::wstring_view variant = {}, bool direct_variant = false,
               SurfaceMotion motion = SurfaceMotion::Forward, uint64_t owner = 0, uint64_t revision = 0,
               D2D1_POINT_2F scroll = {}) {
        if (!animate) { Reset(); draw(); return; }
        // Scrolling takes control of the current list; discard the outgoing page.
        if (pending && key == key_ && owner == owner_ && revision == revision_ &&
            (scroll.x != scroll_.x || scroll.y != scroll_.y)) Reset();
        if (bounds.left != bounds_.left || bounds.top != bounds_.top ||
            bounds.right != bounds_.right || bounds.bottom != bounds_.bottom) Reset();
        bounds_ = bounds;
        scroll_ = scroll;
        if (direct_variant && key == key_ && variant != variant_) {
            // Wheel resizing is direct manipulation: never queue repeated
            // full-pane exits or leave an old fade underneath the next step.
            previous_.reset();
            pending = false;
            variant_ = variant;
        }
        const bool owner_changed = owner != owner_;
        const bool navigated = key != key_ || owner_changed || revision != revision_;
        if (navigated || variant != variant_) {
            // A rapid second navigation starts from the last composed frame.
            previous_ = std::move(current_);
            // Navigation commands own direction. A tab switch or a view change
            // must not replay the last navigation stored on the destination tab.
            direction_ = !navigated || owner_changed || motion == SurfaceMotion::Fade ? 0.0f :
                motion == SurfaceMotion::Backward ? -1.0f : 1.0f;
            key_ = key;
            variant_ = variant;
            owner_ = owner;
            revision_ = revision;
            started_ = now;
            waiting_ = !ready;
            pending = previous_.get() != nullptr;
        }
        if (waiting_ && ready) { waiting_ = false; started_ = now; }
        const auto elapsed = now >= started_ ? now - started_ : 0;
        // Brief enumerations keep the old visual; slow folders reveal their
        // loading surface after a bounded grace period.
        if (waiting_ && elapsed >= kLoadingSurfaceGraceMs) { waiting_ = false; started_ = now; }
        const float t = waiting_ ? 0.0f : std::clamp(
            static_cast<float>(now >= started_ ? now - started_ : 0) / duration, 0.0f, 1.0f);
        const float p = 1.0f - (1.0f - t) * (1.0f - t) * (1.0f - t);
        if (t >= 1.0f) { previous_.reset(); pending = false; }
        // The incoming half keeps moving after the outgoing content is invisible.
        if (p >= 0.5f) previous_.reset();
        if (!pending) incoming_offset_ = 0.0f;
        else if (p > 0.5f) incoming_offset_ = direction_ * distance * (1.0f - p);
        else incoming_offset_.reset();

        ComPtr<ID2D1Image> target;
        dc->GetTarget(&target);
        ComPtr<ID2D1CommandList> incoming;
        if (FAILED(dc->CreateCommandList(&incoming))) { Reset(); draw(); return; }
        dc->SetTarget(incoming.get());
        draw();
        dc->SetTarget(target.get());
        if (FAILED(incoming->Close())) { Reset(); draw(); return; }

        if (!pending) {
            dc->DrawImage(incoming.get());
            current_ = std::move(incoming);
            return;
        }

        // An immediate retarget (e.g. closing tabs in a burst) still shows
        // exactly the outgoing frame. Wrapping it on every switch builds an
        // unbounded chain of nested D2D layers, all replayed on the next draw.
        if (p == 0.0f && previous_.get()) {
            Image(dc, previous_.get(), bounds, 1.0f, 0.0f);
            current_.reset();
            previous_->AddRef();
            current_.p = previous_.get();
            return;
        }

        ComPtr<ID2D1CommandList> composed;
        if (FAILED(dc->CreateCommandList(&composed))) { Reset(); draw(); return; }
        dc->SetTarget(composed.get());
        if (previous_.get()) {
            // Separate the text-bearing phases so old and new labels never
            // become a double-exposed, unreadable heading during navigation.
            Image(dc, previous_.get(), bounds, std::max(0.0f, 1.0f - 2.0f * p),
                  -direction_ * distance * p);
        }
        Image(dc, incoming.get(), bounds, std::max(0.0f, 2.0f * p - 1.0f),
              incoming_offset_.value_or(0.0f));
        dc->SetTarget(target.get());
        if (FAILED(composed->Close())) { Reset(); draw(); return; }
        dc->DrawImage(composed.get());
        current_ = std::move(composed);
    }

private:
    ComPtr<ID2D1CommandList> current_, previous_;
    std::wstring key_;
    std::wstring variant_;
    D2D1_RECT_F bounds_{};
    D2D1_POINT_2F scroll_{};
    uint64_t started_ = 0;
    uint64_t owner_ = 0, revision_ = 0;
    float direction_ = 1.0f;
    std::optional<float> incoming_offset_ = 0.0f;
    bool waiting_ = false;

    static void Image(ID2D1DeviceContext* dc, ID2D1Image* image, D2D1_RECT_F bounds,
                      float opacity, float offset) {
        if (opacity <= 0.0f) return;
        dc->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const auto layer = D2D1::LayerParameters1(bounds, nullptr,
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), opacity);
        dc->PushLayer(layer, nullptr);
        dc->DrawImage(image, D2D1::Point2F(offset, 0));
        dc->PopLayer();
        dc->PopAxisAlignedClip();
    }
};

} // namespace pulse::ui
