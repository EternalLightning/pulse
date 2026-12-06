// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#pragma once
#include "../ui/binary_transition.h"
#include "../ui/view_layout.h"
#include <memory>
#include <set>
#include <tuple>

namespace pulse::app {

class FileGroupState {
public:
    using Groups = std::shared_ptr<const std::vector<ui::DateGroup>>;

    void Reset() { *this = {}; }
    bool HasCollapsedGroups() const noexcept { return all_collapsed_ || !exceptions_.empty(); }

    std::shared_ptr<const ui::FileGroupPositions> Positions(const Groups& groups) {
        if (groups != groups_) {
            groups_ = groups;
            transitions_.clear();
            positions_.reset();
            if (groups_ && HasCollapsedGroups()) Publish();
        }
        return positions_;
    }

    void Set(const Groups& groups, int index, bool collapse, uint64_t now, bool animate) {
        Positions(groups);
        if (transitions_.empty()) {
            for (const auto& group : *groups_) {
                ui::BinaryTransition transition;
                transition.Tick(!IsCollapsed(group), now, false, ui::kGroupExpansionMs);
                transitions_.push_back(transition);
            }
        }
        if (index < 0) {
            all_collapsed_ = collapse;
            exceptions_.clear();
        } else {
            const auto key = Key((*groups_)[static_cast<size_t>(index)]);
            if (collapse == all_collapsed_) exceptions_.erase(key);
            else exceptions_.insert(key);
        }
        for (size_t i = 0; i < transitions_.size(); ++i)
            transitions_[i].Tick(!IsCollapsed((*groups_)[i]), now, animate, ui::kGroupExpansionMs);
        Publish();
    }

    bool Tick(uint64_t now, bool animate) {
        if (!positions_ || !positions_->animating) return false;
        for (auto& transition : transitions_)
            transition.Tick(transition.target > 0.0f, now, animate, ui::kGroupExpansionMs);
        Publish();
        return positions_ && positions_->animating;
    }

private:
    static auto Key(const ui::DateGroup& group) {
        return std::tuple{group.mode, group.bucket, group.label};
    }

    bool IsCollapsed(const ui::DateGroup& group) const {
        return all_collapsed_ != exceptions_.contains(Key(group));
    }

    void Publish() {
        auto result = std::make_shared<ui::FileGroupPositions>();
        result->groups.reserve(groups_->size());
        for (size_t i = 0; i < groups_->size(); ++i) {
            const auto& group = (*groups_)[i];
            const bool collapsed = transitions_.empty() ? IsCollapsed(group) : transitions_[i].target == 0.0f;
            const float expansion = transitions_.empty() ? !collapsed : transitions_[i].value;
            if (!collapsed) result->visible_rows += group.count;
            result->groups.push_back({result->painted_rows, expansion, result->visible_rows, collapsed});
            result->painted_rows += group.count * expansion;
            result->animating |= expansion != (collapsed ? 0.0f : 1.0f);
            result->any_collapsed |= collapsed;
            result->any_expanded |= !collapsed;
        }
        if (!result->animating) transitions_.clear();
        positions_ = result->any_collapsed || result->animating ? std::move(result) : nullptr;
    }

    bool all_collapsed_ = false;
    std::set<std::tuple<ui::GroupMode, unsigned char, std::wstring>> exceptions_;
    Groups groups_;
    std::vector<ui::BinaryTransition> transitions_;
    std::shared_ptr<const ui::FileGroupPositions> positions_;
};

} // namespace pulse::app
