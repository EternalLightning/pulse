// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "batch_conflict_dialog.h"
#include "file_operation_dialog.h"
#include <utility>
#include <variant>

namespace pulse::ui {

using FileConflictDecision = std::variant<ConflictDialogResult, std::vector<ops::ConflictResolution>>;

inline FileConflictDecision PromptFileConflict(HWND owner, const ops::ConflictItemInfo& conflict,
                                               bool dark, D2D1_COLOR_F accent) {
    if (conflict.rows.size() > 1 && !conflict.link_confirmation) {
        BatchConflictLabels labels;
        labels.source = l10n::Get(l10n::StringId::OpSource);
        labels.replace = l10n::Get(l10n::StringId::OpReplaceFile);
        if (auto rows = ShowBatchFileConflictDialog(owner, conflict, labels, dark, accent))
            return std::move(*rows);
        return ConflictDialogResult{};
    }
    return ShowFileConflictDialog(owner, conflict, dark, accent);
}

} // namespace pulse::ui
