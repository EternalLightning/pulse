// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution.

#pragma once
#include "ui_compositor.h"
#include "view_layout.h"
#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace pulse::ui {

class ViewModeTransition {
public:
    static constexpr size_t kMaxIcons = 256;
    static constexpr uint64_t kDuration = 120;
    static constexpr uint64_t kWheelDuration = 100;

    void Reset() {
        current_.clear();
        previous_.clear();
        identity_.clear();
        initialized_ = pending_ = recording_ = matching_ = false;
        progress_ = 1.0f;
        ClearDrawing();
    }

    bool Pending() const { return pending_; }
    size_t CachedIcons() const { return current_.size(); }

    D2D1_RECT_F IconBounds(int source) const {
        const auto found = current_.find(source);
        return found == current_.end() ? D2D1_RECT_F{} : DisplayBounds(found->second);
    }

    template<class Draw>
    void Paint(std::wstring identity, ViewMode mode, D2D1_RECT_F viewport,
               D2D1_POINT_2F scroll, uint64_t revision,
               uint64_t now, bool animate, bool direct, Draw draw, uint64_t mode_revision = 0) {
        if (!animate) { Reset(); draw(); return; }

        const bool input_changed = mode_revision != mode_revision_;
        const bool mode_changed = mode != mode_;
        const bool compatible = initialized_ && identity == identity_ &&
            viewport.left == viewport_.left && viewport.right == viewport_.right && viewport.bottom == viewport_.bottom &&
            (mode_changed || (viewport.top == viewport_.top &&
                ((scroll.x == scroll_.x && scroll.y == scroll_.y && revision == revision_) || input_changed)));
        recording_ = !compatible || mode_changed || scroll.x != scroll_.x || scroll.y != scroll_.y;
        matching_ = compatible && mode_changed && !current_.empty();
        if (matching_) {
            // Sample the last painted size before moving the icon to its new slot.
            for (auto& [_, icon] : current_) icon.initial_scale = Scale(icon);
            previous_.swap(current_);
            started_ = now;
            duration_ = direct ? kWheelDuration : kDuration;
            direct_ = direct;
        } else if (recording_ && compatible && pending_) {
            // Coalesced wheel reversals can change scroll without displaying an intermediate mode.
            previous_.swap(current_);
        }
        if (recording_) current_.clear();
        if (!compatible || matching_) pending_ = matching_;
        if (pending_) {
            const float time = static_cast<float>(now > started_ ? now - started_ : 0) /
                static_cast<float>(duration_);
            if (time >= 1.0f) {
                pending_ = false;
                progress_ = 1.0f;
            } else if (direct_) {
                const float remaining = 1.0f - time;
                progress_ = 1.0f - remaining * remaining * remaining;
            } else {
                progress_ = time * time * (3.0f - 2.0f * time);
            }
        } else progress_ = 1.0f;

        identity_ = std::move(identity);
        mode_ = mode;
        viewport_ = viewport;
        scroll_ = scroll;
        revision_ = revision;
        mode_revision_ = mode_revision;
        initialized_ = true;
        animated_icon_ = false;
        draw();
        if (recording_ && !animated_icon_) pending_ = false;
        recording_ = matching_ = false;
        previous_.clear();
    }

    template<class Signature, class Draw>
    void Render(ID2D1DeviceContext* dc, std::wstring identity, ViewMode mode, D2D1_RECT_F viewport,
                D2D1_POINT_2F scroll, uint64_t revision, uint64_t now, bool animate, bool direct,
                uint64_t mode_revision, Signature signature, Draw draw) {
        reused_ = false;
        Paint(std::move(identity), mode, viewport, scroll, revision, now, animate, direct, [&] {
            const uint64_t key = pending_ ? signature() : 0;
            if (!key) { ClearDrawing(); draw(); return; }
            if (!recording_ && scene_.get() && key == drawing_key_) {
                reused_ = true;
            } else {
                ClearDrawing();
                capturing_ = true;
                const bool recorded = Record(dc, scene_, draw);
                capturing_ = false;
                if (!recorded) { ClearDrawing(); draw(); return; }
                drawing_key_ = key;
            }
            dc->DrawImage(scene_.get());
            for (const auto& picture : pictures_) {
                const float size = Scale(picture.geometry);
                D2D1_MATRIX_3X2_F transform;
                dc->GetTransform(&transform);
                const auto& target = picture.geometry.target;
                dc->SetTransform(D2D1::Matrix3x2F::Scale(size, size,
                    D2D1::Point2F((target.left + target.right) * 0.5f, (target.top + target.bottom) * 0.5f)) * transform);
                dc->DrawImage(picture.commands.get());
                dc->SetTransform(transform);
            }
        }, mode_revision);
        if (!pending_) ClearDrawing();
    }

    template<class Draw>
    void DrawIcon(ID2D1DeviceContext* dc, int source, const D2D1_RECT_F& target, Draw draw) {
        const auto bounds = Icon(source, target);
        if (capturing_) {
            visible_icons_.emplace_back(source, Extent(target));
            const auto icon = current_.find(source);
            if (icon != current_.end() && icon->second.initial_scale < 1.0f) {
                IconPicture picture{icon->second, {}};
                if (Record(dc, picture.commands, [&] { draw(target); })) {
                    pictures_.push_back(std::move(picture));
                    return;
                }
            }
        }
        draw(bounds);
    }

    bool ReusedFrame() const { return reused_; }
    template<class Visit>
    void RetainIcons(Visit visit) const {
        for (const auto& [source, extent] : visible_icons_) visit(source, extent);
    }

    D2D1_RECT_F Icon(int source, const D2D1_RECT_F& target) {
        if (recording_ && current_.size() < kMaxIcons && target.left < viewport_.right &&
            target.right > viewport_.left && target.top < viewport_.bottom && target.bottom > viewport_.top) {
            IconGeometry icon{target, 1.0f};
            if (pending_) {
                const auto old = previous_.find(source);
                if (old != previous_.end()) {
                    icon.initial_scale = matching_ ? std::clamp(
                        Extent(old->second.target) * old->second.initial_scale / Extent(target), 0.84f, 0.94f)
                        : old->second.initial_scale;
                    animated_icon_ |= icon.initial_scale < 1.0f;
                }
            }
            current_.emplace(source, icon);
            return DisplayBounds(icon);
        }
        if (!recording_ && pending_) {
            const auto found = current_.find(source);
            if (found != current_.end()) return DisplayBounds({target, found->second.initial_scale});
        }
        return target;
    }

private:
    struct IconGeometry {
        D2D1_RECT_F target;
        float initial_scale;
    };
    struct IconPicture {
        IconGeometry geometry;
        ComPtr<ID2D1CommandList> commands;
    };

    void ClearDrawing() {
        scene_.reset();
        pictures_.clear();
        visible_icons_.clear();
        capturing_ = reused_ = false;
        drawing_key_ = 0;
    }

    template<class Draw>
    static bool Record(ID2D1DeviceContext* dc, ComPtr<ID2D1CommandList>& out, Draw draw) {
        if (FAILED(dc->CreateCommandList(&out))) return false;
        ComPtr<ID2D1Image> target;
        dc->GetTarget(&target);
        dc->SetTarget(out.get());
        draw();
        dc->SetTarget(target.get());
        return out.get() && SUCCEEDED(out->Close());
    }

    static float Extent(const D2D1_RECT_F& rect) {
        return std::max(rect.right - rect.left, rect.bottom - rect.top);
    }
    float Scale(const IconGeometry& icon) const {
        return pending_ ? icon.initial_scale + (1.0f - icon.initial_scale) * progress_ : 1.0f;
    }
    D2D1_RECT_F DisplayBounds(const IconGeometry& icon) const {
        const auto& bounds = icon.target;
        const float inset = (1.0f - Scale(icon)) * 0.5f;
        const float x = (bounds.right - bounds.left) * inset;
        const float y = (bounds.bottom - bounds.top) * inset;
        return {bounds.left + x, bounds.top + y, bounds.right - x, bounds.bottom - y};
    }

    // Keep a single target drawing only while its icon sizes are changing.
    ComPtr<ID2D1CommandList> scene_;
    std::vector<IconPicture> pictures_;
    std::vector<std::pair<int, float>> visible_icons_;
    uint64_t drawing_key_ = 0;
    bool capturing_ = false, reused_ = false;
    std::unordered_map<int, IconGeometry> current_, previous_;
    std::wstring identity_;
    ViewMode mode_ = ViewMode::Details;
    D2D1_RECT_F viewport_{};
    D2D1_POINT_2F scroll_{};
    uint64_t revision_ = 0, mode_revision_ = 0, started_ = 0, duration_ = kDuration;
    float progress_ = 1.0f;
    bool initialized_ = false, pending_ = false, recording_ = false, matching_ = false;
    bool animated_icon_ = false, direct_ = false;
};

} // namespace pulse::ui
