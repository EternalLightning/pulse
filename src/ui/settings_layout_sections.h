// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// Included inside ui_renderer_internal.h's anonymous namespace.
constexpr float kSettingsFirstSectionGapDip = 12.0f;
constexpr float kSettingsSingleRowDip = 52.0f; // 32 DIP control and 10 DIP on either side
constexpr float kSettingsStackedRowDip = 86.0f;
constexpr float kSettingsRowMinDip = 64.0f;
constexpr float kSettingsRowPaddingDip = 10.0f;
constexpr float kSettingsTextGapDip = 2.0f;
float LayoutSettingsActions(float left, float right, float top, float scale,
                            const std::wstring_view* labels, int count, D2D1_RECT_F* output,
                            const fluent::Painter* painter, bool wrap_text);
float SettingsCaptionHeight(std::wstring_view description, float width, float scale,
                            const fluent::Painter* painter);

float LayoutFileCheck(SettingsLayout& layout, const WindowViewModel& vm, float scale, float y,
                      const fluent::Painter* painter) {
    const float left = layout.content.left + 20 * scale;
    const float right = layout.content.right - 20 * scale;
    const float inset = 16 * scale;
    const float inner_width = right - left - 2 * inset;
    for (int i = 0; i < 2; ++i) {
        auto& card = layout.checks[i];
        const auto& form = vm.settings_file_check[i];
        const float top = i ? y + 12 * scale : y;
        y = top + inset;
        const auto line = [&](float height, float gap) {
            const auto r = D2D1::RectF(left + inset, y, right - inset, y + height * scale);
            y = r.bottom + gap * scale;
            return r;
        };
        const auto reveal = [&](float h, float progress) {
            const float visible = h * progress;
            const auto r = D2D1::RectF(left + inset, y, right - inset, y + visible);
            y = r.bottom + 8 * scale * progress;
            return r;
        };
        card.title = line(22, 14);
        const float browse = std::max(80 * scale, painter ?
            painter->MeasureButtonWidth(l10n::Get(l10n::StringId::DupBrowse)) : 88 * scale);
        for (int path = 0; path < 2; ++path) {
            if (path == 1) {
                card.algorithm_label = line(22, 4);
                auto& choice = card.actions[CheckAlgorithm];
                choice = line(32, 14);
                choice.right = std::min(choice.right, choice.left + 336 * scale);
            }
            card.path_label[path] = line(22, 4);
            auto& field = card.actions[path ? CheckReferencePath : CheckFilePath];
            auto& button = card.actions[path ? CheckReference : CheckFile];
            const bool stack = inner_width < browse + 136 * scale;
            field = line(32, stack ? 8.0f : 14.0f);
            button = stack ? line(32, 14) : field;
            button.left = button.right - browse;
            if (!stack) field.right = button.left - 8 * scale;
        }
        const bool result = !i && !form.DisplayHash().empty();
        if (result) {
            const float height = painter ? painter->MeasureWrappedCodeHeight(form.DisplayHash(), inner_width) : 26 * scale;
            card.hash = reveal(height, form.hash_progress);
        }
        if (!form.DisplayStatus().empty()) {
            card.status = reveal(SettingsCaptionHeight(form.DisplayStatus(), inner_width, scale, painter), form.status_progress);
        }
        const float width = 104 * scale, gap = 8 * scale;
        const int count = i ? 1 : result ? 4 : 2;
        const int columns = std::max(1, static_cast<int>((inner_width + gap) / (width + gap)));
        const int base_rows = i ? 0 : 1 / columns;
        const int extra_rows = (count - 1) / columns - base_rows;
        const float last_row = y + (base_rows + extra_rows * form.hash_progress) * 40 * scale;
        const int actions[] = {form.busy ? CheckCancel : CheckRun, CheckSign, CheckSave, CheckCopy};
        for (int j = 0; j < count; ++j) {
            const float edge = right - inset - (j % columns) * (width + gap);
            const float row = last_row - (j / columns) * 40 * scale;
            card.actions[actions[j]] = D2D1::RectF(edge - width, row, edge, row + 32 * scale);
        }
        card.bounds = D2D1::RectF(left, top, right, last_row + 32 * scale + inset);
        y = card.bounds.bottom;
    }
    return y;
}

float LayoutSettingsHomeQuickAccess(SettingsLayout& l, const WindowViewModel& vm, float scale,
                                    float y, const fluent::Painter* painter) {
    const float left = l.content.left + 20 * scale, right = l.content.right - 20 * scale;
    const float width = std::max(1.0f, right - left);
    y += 20 * scale;
    const std::wstring_view actions[] = {l10n::Pick(L"添加文件夹…", L"Add folder…"),
        l10n::Get(l10n::StringId::RestoreDefaults)};
    D2D1_RECT_F buttons[2]{};
    y = LayoutSettingsActions(left, right, y, scale, actions, 2, buttons, painter, false) + 8 * scale;
    l.home_access_add = buttons[0]; l.home_access_reset = buttons[1];
    const auto section = [&](int index) {
        y += 16 * scale;
        l.home_access_sections[index] = D2D1::RectF(left, y, right, y + 28 * scale);
        y += 32 * scale;
    };
    const auto builtin = [&](int bit) {
        l.home_access_builtin[bit] = D2D1::RectF(left, y, right, y + 64 * scale);
        y += 68 * scale;
    };
    section(0);
    for (const int bit : model::kHomeQuickAccessFolderBits) builtin(bit);
    section(1);
    const bool stacked = width < 560 * scale;
    for (const auto& folder : vm.settings_home_access_folders) {
        SettingsLayout::HomeAccessFolder row;
        const float text_right = stacked ? right - 16 * scale : right - 144 * scale;
        const float caption = SettingsCaptionHeight(folder.path, text_right - left - 16 * scale, scale, painter);
        row.title = D2D1::RectF(left + 16 * scale, y + 10 * scale, text_right, y + 34 * scale);
        row.path = D2D1::RectF(left + 16 * scale, y + 36 * scale, text_right, y + 36 * scale + caption);
        const float text_bottom = row.path.bottom + 12 * scale;
        row.card = D2D1::RectF(left, y, right, std::max(y + 76 * scale, text_bottom) + (stacked ? 40 * scale : 0.0f));
        const float controls_top = stacked ? row.card.bottom - 44 * scale : (row.card.top + row.card.bottom - 32 * scale) * 0.5f;
        row.remove = D2D1::RectF(right - 48 * scale, controls_top, right - 16 * scale, controls_top + 32 * scale);
        row.down = D2D1::RectF(row.remove.left - 40 * scale, controls_top, row.remove.left - 8 * scale, controls_top + 32 * scale);
        row.up = D2D1::RectF(row.down.left - 40 * scale, controls_top, row.down.left - 8 * scale, controls_top + 32 * scale);
        l.home_access_folders.push_back(row);
        y = row.card.bottom + 4 * scale;
    }
    if (vm.settings_home_access_folders.empty()) {
        l.home_access_empty = D2D1::RectF(left + 16 * scale, y + 8 * scale, right - 16 * scale, y + 36 * scale);
        y = l.home_access_empty.bottom + 8 * scale;
    }
    section(2);
    for (const int bit : model::kHomeQuickAccessSystemBits) builtin(bit);
    return y + 20 * scale;
}

float LayoutSettingsShortcuts(SettingsLayout& l, const WindowViewModel& vm, float scale,
                              float y, const fluent::Painter* painter) {
    const float left = l.content.left + 20 * scale, right = l.content.right - 20 * scale;
    const float width = std::max(1.0f, right - left);
    y += 20 * scale;
    const auto reset = l10n::Pick(L"恢复全部快捷键…", L"Reset all shortcuts…");
    const float reset_w = painter ? painter->MeasureButtonWidth(reset) : 180 * scale;
    const bool stack_actions = width < reset_w + 220 * scale;
    const float field_right = stack_actions ? right : right - reset_w - 12 * scale;
    l.shortcut_search = D2D1::RectF(left, y, field_right - 36 * scale, y + 32 * scale);
    l.shortcut_clear = D2D1::RectF(field_right - 32 * scale, y, field_right, y + 32 * scale);
    if (stack_actions) y += 40 * scale;
    l.shortcut_reset_all = D2D1::RectF(std::max(left, right - reset_w), y, right, y + 32 * scale);
    y += 44 * scale;
    // Reuse global-search capture and its existing action IDs on this page.
    l.global_search_row = D2D1::RectF(left, y, right, y + 64 * scale);
    const auto& hotkey_text = vm.settings_global_search_capturing ? l10n::Get(l10n::StringId::GlobalSearchRecording)
                                                                : vm.settings_global_search_hotkey;
    const float hotkey_width = std::min(width - 32 * scale, std::max(176 * scale,
        painter ? painter->MeasureButtonWidth(hotkey_text) : 176 * scale));
    const bool stacked_global = width < 430 * scale || width < hotkey_width + 240 * scale;
    l.global_search_hotkey_button = D2D1::RectF(stacked_global ? left + 16 * scale : right - 16 * scale - hotkey_width,
        y + (stacked_global ? 44 : 16) * scale, right - 16 * scale, y + (stacked_global ? 76 : 48) * scale);
    if (stacked_global) l.global_search_row.bottom = y + 88 * scale;
    l.global_search_hotkey_row = l.global_search_row;
    y = l.global_search_row.bottom + 16 * scale;
    if (!vm.settings_global_search_error.empty()) {
        l.shortcut_global_error = D2D1::RectF(left, y, right,
            y + SettingsCaptionHeight(vm.settings_global_search_error, width, scale, painter));
        y = l.shortcut_global_error.bottom + 12 * scale;
    }
    std::wstring previous_group;
    for (const auto& row : vm.settings_shortcuts) {
        SettingsLayout::ShortcutRow geometry;
        if (row.group != previous_group) {
            y += 12 * scale;
            geometry.group = D2D1::RectF(left, y, right, y + 28 * scale);
            y += 32 * scale;
            previous_group = row.group;
        }
        const bool stacked = width < 560 * scale;
        geometry.card = D2D1::RectF(left, y, right, y + (stacked ? 92 : 56) * scale);
        const float controls_top = y + (stacked ? 48 : 12) * scale;
        geometry.reset = D2D1::RectF(right - 44 * scale, controls_top, right - 12 * scale, controls_top + 32 * scale);
        geometry.remove = D2D1::RectF(geometry.reset.left - 40 * scale, controls_top,
            geometry.reset.left - 8 * scale, controls_top + 32 * scale);
        geometry.binding = D2D1::RectF(stacked ? left + 16 * scale : std::max(left + width * 0.4f, geometry.remove.left - 198 * scale),
            controls_top, geometry.remove.left - 8 * scale, controls_top + 32 * scale);
        geometry.title = D2D1::RectF(left + 16 * scale, y + 12 * scale,
            stacked ? right - 16 * scale : geometry.binding.left - 12 * scale, y + 40 * scale);
        l.shortcut_rows.push_back(geometry);
        y = geometry.card.bottom + 4 * scale;
    }
    if (vm.settings_shortcuts.empty()) {
        l.shortcut_empty = D2D1::RectF(left, y + 12 * scale, right, y + 44 * scale);
        y = l.shortcut_empty.bottom;
    }
    return y + 20 * scale;
}

struct SettingsToggleGeometry {
    D2D1_RECT_F title{}, description{}, control{}, icon{};
};
float SettingsTitleHeight(float scale, const fluent::Painter* painter) {
    return std::max(24.0f * scale, painter ? painter->MeasureButtonHeight() - 8.0f * scale : 0.0f);
}
float SettingsCaptionHeight(std::wstring_view description, float width, float scale,
                           const fluent::Painter* painter) {
    return description.empty() ? 0.0f : std::max(18.0f * scale,
        painter ? painter->MeasureWrappedCaptionHeight(description, std::max(1.0f, width)) : 18.0f * scale);
}
float SettingsToggleHeight(float width, std::wstring_view description, float scale,
                           const fluent::Painter* painter, float control_reserve_dip = 72.0f) {
    const float caption = SettingsCaptionHeight(description, width - (54.0f + control_reserve_dip) * scale, scale, painter);
    const float text = SettingsTitleHeight(scale, painter) + (caption > 0 ? kSettingsTextGapDip * scale + caption : 0);
    return std::max(kSettingsRowMinDip * scale, text + 2.0f * kSettingsRowPaddingDip * scale);
}
SettingsToggleGeometry SettingsToggleBounds(const D2D1_RECT_F& row, std::wstring_view description,
                                           float scale, const fluent::Painter* painter,
                                           float control_reserve_dip = 72.0f) {
    SettingsToggleGeometry result;
    const float left = row.left + 54.0f * scale, right = row.right - control_reserve_dip * scale;
    const float title = SettingsTitleHeight(scale, painter);
    const float caption = SettingsCaptionHeight(description, right - left, scale, painter);
    const float text = title + (caption > 0 ? kSettingsTextGapDip * scale + caption : 0);
    const float top = row.top + std::max(kSettingsRowPaddingDip * scale, (row.bottom - row.top - text) * 0.5f);
    result.title = D2D1::RectF(left, top, right, top + title);
    result.description = D2D1::RectF(left, result.title.bottom + kSettingsTextGapDip * scale,
        right, result.title.bottom + kSettingsTextGapDip * scale + caption);
    const float center = (row.top + row.bottom) * 0.5f;
    const float switch_right = row.right - (control_reserve_dip - 56.0f) * scale;
    result.control = D2D1::RectF(switch_right - 44.0f * scale, center - 16.0f * scale,
        switch_right, center + 16.0f * scale);
    result.icon = D2D1::RectF(row.left + 16.0f * scale, center - 12.0f * scale,
        row.left + 40.0f * scale, center + 12.0f * scale);
    return result;
}
D2D1_RECT_F CenterSettingsControl(D2D1_RECT_F control, const D2D1_RECT_F& row) {
    const float height = control.bottom - control.top;
    control.top = (row.top + row.bottom - height) * 0.5f;
    control.bottom = control.top + height;
    return control;
}

float LayoutSettingsActions(float left, float right, float top, float scale,
                            const std::wstring_view* labels, int count, D2D1_RECT_F* output,
                            const fluent::Painter* painter, bool wrap_text = false) {
    const float gap = 8 * scale;
    std::vector<float> widths;
    std::vector<float> heights;
    for (int i = 0; i < count; ++i) {
        const float width = std::min(right - left, std::max(96 * scale,
            painter ? painter->MeasureButtonWidth(labels[i]) : 120 * scale));
        widths.push_back(width);
        heights.push_back(wrap_text && painter
            ? painter->MeasureWrappedButtonHeight(labels[i], width) : 32 * scale);
    }
    for (int first = 0; first < count;) {
        int end = first + 1;
        float width = widths[first];
        while (end < count && width + gap + widths[end] <= right - left) {
            width += gap + widths[end++];
        }
        float row_height = 32 * scale;
        for (int i = first; i < end; ++i) row_height = std::max(row_height, heights[i]);
        float x = right - width;
        for (int i = first; i < end; ++i) {
            output[i] = D2D1::RectF(x, top, x + widths[i], top + row_height);
            x += widths[i] + gap;
        }
        first = end;
        top += row_height + gap;
    }
    return top;
}

float LayoutSettingsActions(float left, float right, float top, float scale,
                            const l10n::StringId* labels, int count, D2D1_RECT_F* output,
                            const fluent::Painter* painter) {
    std::vector<std::wstring_view> text;
    for (int i = 0; i < count; ++i) text.push_back(l10n::Get(labels[i]));
    return LayoutSettingsActions(left, right, top, scale, text.data(), count, output, painter);
}

std::wstring_view RecycleDuplicateGroupLabel() {
    return l10n::Pick(L"回收其余副本…", L"Recycle extras…");
}

float LayoutSettingsDuplicates(SettingsLayout& l, const WindowViewModel& vm, float scale,
                               float y, const fluent::Painter* painter, bool include_offscreen = false) {
    using I = l10n::StringId;
    const float card_left = l.content.left + 20 * scale;
    const float card_right = l.content.right - 20 * scale;
    const float left = card_left + 16 * scale, right = card_right - 16 * scale;
    const float available = std::max(1.0f, right - left);
    const float text_left = card_left + 54 * scale;
    const auto button_width = [&](std::wstring_view text) {
        return painter ? painter->MeasureButtonWidth(text) : 120 * scale;
    };
    const auto caption_height = [&](std::wstring_view text, float width) {
        return text.empty() ? 0.0f : std::max(18 * scale, painter
            ? painter->MeasureWrappedCaptionHeight(text, width) : 36 * scale);
    };
    const auto button_height = [&](std::wstring_view text, float width) {
        return painter ? painter->MeasureWrappedButtonHeight(text, width) : 32 * scale;
    };
    y += 18 * scale;
    const float options_top = y;
    const I scopes[] = {I::DupScopeFolder, I::DupScopeDrive, I::DupScopeAll};
    float scope_item_width = 80 * scale;
    for (const I id : scopes)
        scope_item_width = std::max(scope_item_width, button_width(l10n::Get(id)) + 6 * scale);
    const float scope_width = std::max(300 * scale, scope_item_width * 3);
    l.dup_scope_stacked = scope_width > available;
    const bool scope_below = card_right - card_left < 560 * scale ||
        available - scope_width < 180 * scale;
    const float scope_label_right = scope_below ? right : right - scope_width - 12 * scale;
    l.dup_scope_label = D2D1::RectF(text_left, y + 10 * scale, scope_label_right, y + 34 * scale);
    const float hint_height = caption_height(vm.dup_hint, scope_label_right - text_left);
    l.dup_hint = D2D1::RectF(text_left, y + 35 * scale, scope_label_right,
        y + 35 * scale + hint_height);
    const float scope_top = scope_below ? l.dup_hint.bottom + 12 * scale : y + 16 * scale;
    for (int i = 0; i < 3; ++i) {
        const float width = scope_width / 3;
        const float x = l.dup_scope_stacked ? left : right - scope_width + i * width;
        const float top = scope_top + (l.dup_scope_stacked ? i * 40 * scale : 0);
        l.dup_scope[i] = D2D1::RectF(x, top,
            l.dup_scope_stacked ? right : x + width, top + 32 * scale);
    }
    y = std::max(l.dup_hint.bottom, l.dup_scope[2].bottom) + 12 * scale;
    l.dup_scope_row = D2D1::RectF(card_left, options_top, card_right, y);
    if (!scope_below) for (auto& control : l.dup_scope)
        control = CenterSettingsControl(control, l.dup_scope_row);

    if (vm.dup_scope == 0 || vm.dup_scope == 1) {
        const float target_top = y;
        l.dup_target_label = D2D1::RectF(text_left, y + 10 * scale, right, y + 34 * scale);
        if (vm.dup_scope == 0) {
            const auto& label = l10n::Get(I::DupBrowse);
            const float width = std::min(available, std::max(96 * scale, button_width(label)));
            const bool below = card_right - card_left < 560 * scale;
            const float top = y + (below ? 66 : 16) * scale;
            l.dup_browse = D2D1::RectF(right - width, top, right, top + button_height(label, width));
            l.dup_target_label.right = below ? right : l.dup_browse.left - 12 * scale;
            l.dup_target_summary = D2D1::RectF(below ? left : text_left, y + 35 * scale,
                below ? right : l.dup_browse.left - 12 * scale, y + 56 * scale);
            y = std::max(y + 64 * scale, l.dup_browse.bottom + 12 * scale);
        } else {
            const bool below = card_right - card_left < 560 * scale;
            const float choices_left = below ? left : left + 220 * scale;
            if (!below) l.dup_target_label.right = choices_left - 12 * scale;
            std::vector<std::wstring_view> labels;
            for (const auto& drive : vm.dup_drives) labels.push_back(drive.label);
            l.dup_drives.resize(labels.size());
            const float bottom = LayoutSettingsActions(choices_left, right,
                y + (below ? 48 : 16) * scale, scale, labels.data(),
                static_cast<int>(labels.size()), l.dup_drives.data(), painter, true);
            y = std::max(y + 64 * scale, bottom + 4 * scale);
        }
        l.dup_target_row = D2D1::RectF(card_left, target_top, card_right, y);
        if (vm.dup_scope == 0 && card_right-card_left >= 560*scale)
            l.dup_browse = CenterSettingsControl(l.dup_browse, l.dup_target_row);
    }

    l.dup_skip_small_row = D2D1::RectF(card_left, y, card_right, y + kSettingsSingleRowDip * scale);
    const auto skip_bounds = SettingsToggleBounds(l.dup_skip_small_row, L"", scale, painter);
    l.dup_skip_small_label = skip_bounds.title;
    l.dup_skip_small_switch = skip_bounds.control;
    y = l.dup_skip_small_row.bottom;

    const float min_width = std::min(scope_width, available);
    const float min_label_right = scope_below ? right : right - min_width - 12 * scale;
    l.dup_min_row = D2D1::RectF(card_left, y, card_right,
        y + (scope_below ? kSettingsStackedRowDip : kSettingsSingleRowDip) * scale);
    const float min_label_top = y + (scope_below ? 10 : 14) * scale;
    l.dup_min_label = D2D1::RectF(text_left, min_label_top, min_label_right, min_label_top + 24 * scale);
    const float min_choice_top = scope_below ? l.dup_min_label.bottom + 8 * scale : y + 10 * scale;
    for (int i = 0; i < 3; ++i)
        l.dup_min_size[i] = D2D1::RectF(right - min_width + i * min_width / 3, min_choice_top,
            right - min_width + (i + 1) * min_width / 3, min_choice_top + 32 * scale);
    y = l.dup_min_row.bottom;

    const float actions_top = y;
    const std::wstring_view actions[] = {l10n::Get(I::Cancel), l10n::Get(I::DupScan)};
    D2D1_RECT_F action_rects[2]{};
    y = LayoutSettingsActions(left, right, y + 12 * scale, scale, actions, 2, action_rects, painter, true) + 4 * scale;
    l.dup_cancel = action_rects[0]; l.dup_scan = action_rects[1];
    l.dup_actions_row = D2D1::RectF(card_left, actions_top, card_right, y);
    l.duplicate_options = D2D1::RectF(card_left, options_top, card_right, y);
    y += 24 * scale;
    if (vm.dup_show_progress) {
        l.dup_progress = D2D1::RectF(card_left, y, card_right, y + 72 * scale);
        y += 84 * scale;
    }
    if (!vm.dup_empty.empty()) {
        l.dup_empty = D2D1::RectF(card_left, y, card_right,
            y + caption_height(vm.dup_empty, card_right - card_left));
        y = l.dup_empty.bottom + 12 * scale;
    }

    const bool files_below = available < 300 * scale;
    const float file_height = (files_below ? 72.0f : 40.0f) * scale;
    const float keep_width = std::min(available,
        std::max(88 * scale, button_width(l10n::Get(I::DupKeep)) + 16 * scale));
    const std::wstring_view group_actions[] = {
        l10n::Get(I::DupIgnoreGroup), RecycleDuplicateGroupLabel()
    };
    const auto groups = vm.DuplicateGroups();
    // All group actions have the same wrapping. Measure once, then translate visible rows.
    D2D1_RECT_F buttons[2]{};
    const float action_height = LayoutSettingsActions(left, right, 0, scale,
        group_actions, 2, buttons, painter, true) - 8 * scale;
    const float overscan = 64 * scale;
    for (size_t g = 0; g < groups.size(); ++g) {
        const float files_top = y + 48 * scale;
        const float delete_top = files_top + static_cast<float>(groups[g].files.size()) * file_height + 8 * scale;
        const auto card = D2D1::RectF(card_left, y, card_right, delete_top + action_height + 12 * scale);
        if (include_offscreen || VisibleInContent(card, l.content, overscan)) {
            if (l.dup_group_cards.empty()) l.dup_first_group = g;
            l.dup_group_cards.push_back(card);
            const auto action = [delete_top](D2D1_RECT_F r) {
                r.top += delete_top;
                r.bottom += delete_top;
                return r;
            };
            l.dup_group_ignore.push_back(action(buttons[0]));
            l.dup_group_delete.push_back(action(buttons[1]));
            const size_t first = include_offscreen ? 0 : static_cast<size_t>(
                std::max(0.0f, (l.content.top - overscan - files_top) / file_height));
            for (size_t f = first; f < groups[g].files.size(); ++f) {
                const float top = files_top + static_cast<float>(f) * file_height;
                if (!include_offscreen && top > l.content.bottom + overscan) break;
                l.dup_keep.push_back(D2D1::RectF(right - keep_width,
                    top + (files_below ? 36 : 4) * scale, right,
                    top + (files_below ? 68 : 36) * scale));
                l.dup_open.push_back(D2D1::RectF(left, top,
                    files_below ? right : right - keep_width - 12 * scale, top + 36 * scale));
                l.dup_keep_group.push_back(static_cast<int>(g));
                l.dup_keep_file.push_back(static_cast<int>(f));
                l.dup_open_group.push_back(static_cast<int>(g));
                l.dup_open_file.push_back(static_cast<int>(f));
            }
        }
        y = card.bottom + 12 * scale;
    }
    if (vm.dup_show_delete_all) {
        const std::wstring_view label = vm.dup_delete_all;
        y = LayoutSettingsActions(left, right, y, scale, &label, 1, &l.dup_delete_all, painter, true) + 8 * scale;
    }
    return y;
}

D2D1_RECT_F SettingsChoiceBounds(D2D1_RECT_F r, float width, float scale, bool narrow) {
    const auto control = D2D1::RectF(narrow ? r.left+16*scale : r.right-(width+16)*scale,
        r.bottom-44*scale, r.right-16*scale, r.bottom-12*scale);
    return narrow ? control : CenterSettingsControl(control, r);
}

float LayoutSettingsGeneral(SettingsLayout& l, const WindowViewModel& vm, float scale,
                            float y, const fluent::Painter* painter) {
    const float left = l.content.left + 20*scale, right = l.content.right - 20*scale;
    const bool narrow = right - left < 560*scale;
    const float simple_height = narrow ? kSettingsStackedRowDip : kSettingsSingleRowDip;
    bool group_has_row = false;
    auto row = [&](float h) {
        if(group_has_row) y += 4*scale;
        group_has_row=true;
        auto r=D2D1::RectF(left,y,right,y+h*scale); y=r.bottom; l.category_rows.push_back(r); return r;
    };
    auto toggle_row = [&](l10n::StringId description) {
        return row(SettingsToggleHeight(right - left, l10n::Get(description), scale, painter) / scale);
    };
    using I = l10n::StringId;
    float group_top = 0;
    auto end_group = [&]() {
        if (l.section_count) l.group[l.section_count-1]=D2D1::RectF(left,group_top,right,y);
    };
    auto section = [&](I title) {
        end_group();
        y += (l.section_count ? 24.0f : kSettingsFirstSectionGapDip) * scale;
        const int i=l.section_count++;
        l.section_title[i]=title;
        l.section[i]=D2D1::RectF(left,y,right,y+28*scale);
        y+=28*scale;
        group_top=y;
        group_has_row=false;
    };
    auto choice = [&](D2D1_RECT_F r, float width) {
        return SettingsChoiceBounds(r, width, scale, narrow);
    };
    auto segments = [&](D2D1_RECT_F r, D2D1_RECT_F* output, int count, float width) {
        auto c=choice(r,width); const float w=(c.right-c.left)/count;
        for(int i=0;i<count;++i) output[i]=D2D1::RectF(c.left+i*w,c.top,c.left+(i+1)*w,c.bottom);
    };
    if (vm.settings_page==0) {
        section(I::SettingsSecThemeColor);
        l.theme_row=row(narrow ? 132.0f : 102.0f);
        const float tw=(std::min)(96*scale,(right-left-32*scale)/3);
        const float tile_left=narrow ? left+16*scale : right-16*scale-3*tw;
        for(int i=0;i<3;++i) {
            l.theme_tile[i]=D2D1::RectF(tile_left+i*tw+4*scale,
                l.theme_row.bottom-90*scale,tile_left+(i+1)*tw-4*scale,l.theme_row.bottom-12*scale);
            if (!narrow) l.theme_tile[i] = CenterSettingsControl(l.theme_tile[i], l.theme_row);
        }
        l.accent_card = row(simple_height);
        const auto accent = choice(l.accent_card, 216);
        l.accent_system = D2D1::RectF(right - 116 * scale, accent.top, right - 16 * scale, accent.bottom);
        l.accent_picker = D2D1::RectF(right - 232 * scale, accent.top, right - 124 * scale, accent.bottom);
        // The tiles reuse SettingsEffect's existing hit regions and controller.
        // A single tile selector avoids duplicate controls for the same setting.
        const int effect_columns = right-left < 440*scale ? 2 : 4;
        const int effect_rows = kWindowEffectCount/effect_columns;
        const float effect_top = 42.0f;
        l.effect_card=row(effect_top+82.0f*effect_rows+4.0f);
        l.effect_choice = {};
        const float effect_gap=8*scale;
        const float effect_width=(right-left-32*scale-effect_gap*(effect_columns-1))/effect_columns;
        for(int i=0;i<kWindowEffectCount;++i) {
            const float tile_x=left+16*scale+(i%effect_columns)*(effect_width+effect_gap);
            const float tile_y=l.effect_card.top+effect_top*scale+(i/effect_columns)*82*scale;
            l.effect_row[i]=D2D1::RectF(tile_x,tile_y,tile_x+effect_width,tile_y+74*scale);
    }
        section(I::SettingsSecBackground);
        l.wallpaper_card=row(narrow ? 124.0f : 80.0f);
        l.wallpaper_preview=D2D1::RectF(left+16*scale,l.wallpaper_card.top+12*scale,left+112*scale,l.wallpaper_card.top+68*scale);
        const float cw=painter ? painter->MeasureButtonWidth(l10n::Get(l10n::StringId::Clear)) : 80*scale;
        const float bw=painter ? painter->MeasureButtonWidth(l10n::Get(l10n::StringId::ChooseImage)) : 120*scale;
        l.wallpaper_clear=D2D1::RectF(right-16*scale-cw,y-44*scale,right-16*scale,y-12*scale);
        l.wallpaper_choose=D2D1::RectF(l.wallpaper_clear.left-8*scale-bw,y-44*scale,l.wallpaper_clear.left-8*scale,y-12*scale);
        if (!narrow) {
            l.wallpaper_clear = CenterSettingsControl(l.wallpaper_clear, l.wallpaper_card);
            l.wallpaper_choose = CenterSettingsControl(l.wallpaper_choose, l.wallpaper_card);
        }
        l.wallpaper_look_card=row(narrow ? 98.0f : 64.0f); l.wallpaper_look_value=choice(l.wallpaper_look_card,112);
        l.wallpaper_blur_card=row(simple_height); segments(l.wallpaper_blur_card,l.wallpaper_blur_row,3,282);
        section(I::SettingsSecTextLanguage);
        l.language_card=row(simple_height); l.language_choice=choice(l.language_card,176);
        const float text_render_width = right - left - (narrow ? 70.0f : 364.0f) * scale;
        const float text_render_caption = SettingsCaptionHeight(l10n::Get(I::SettingsTextRenderDesc),
            text_render_width, scale, painter);
        const float text_render_height = 35.0f + text_render_caption / scale + (narrow ? 56.0f : 10.0f);
        l.text_render_card=row(std::max(narrow ? 98.0f : 64.0f,text_render_height));
        segments(l.text_render_card,l.text_render_row,3,282);
    } else if (vm.settings_page==6) {
        section(I::SettingsSecOpenSelect);
        l.blank_click_row=toggle_row(I::SettingsBlankClickBackDesc);
        section(I::SettingsSecVisibleItems);
        l.hidden_files_row = row(kSettingsSingleRowDip);
        l.protected_files_row=toggle_row(I::SettingsShowProtectedDesc);
        l.folder_sort_card=row(narrow ? 98.0f : 64.0f); segments(l.folder_sort_card,l.folder_sort_row,3,282);
        l.auto_folder_size_row=toggle_row(I::AutoFolderSizeDesc);
        section(I::SettingsSecListLook);
        const float image_caption = SettingsCaptionHeight(l10n::Get(I::ImageFolderViewDesc),
            right - left - (narrow ? 70.0f : 442.0f) * scale, scale, painter);
        l.image_view_card = row(std::max(narrow ? 98.0f : 64.0f, image_caption / scale + (narrow ? 91.0f : 45.0f)));
        segments(l.image_view_card, l.image_view_row, 4, 360);
        l.density_card=row(simple_height); segments(l.density_card,l.density_row,3,282);
        const I list_descriptions[] = {I::ListSmartDateDesc, I::ListZebraRowsDesc, I::ListSizeBarDesc};
        for(size_t i=0;i<std::size(l.list_style_row);++i) l.list_style_row[i]=toggle_row(list_descriptions[i]);
        l.performance_row=toggle_row(I::SettingsShowPerformanceDesc);
    } else if (vm.settings_page==7) {
        section(I::SettingsSecOpenLocation);
        l.new_tab_row=toggle_row(I::SettingsNewTabHomeDesc);
        l.external_open_card=row(simple_height);
        l.external_open_choice=choice(l.external_open_card,224);
        section(I::SettingsSecTabs);
        l.vertical_tabs_row=toggle_row(I::VerticalTabsDesc);
        l.pinned_names_row=toggle_row(I::PinnedNamesDesc);
        l.last_tab_row=toggle_row(I::CloseLastTabWindowDesc);
        l.wallpaper_fit_card=row(narrow ? 98.0f : 64.0f);
        const float fit_width = painter ? painter->MeasureButtonWidth(l10n::Get(I::MatchWindowSize))/scale : 164.0f;
        l.wallpaper_fit=choice(l.wallpaper_fit_card,fit_width);
        l.window_size_lock_row=toggle_row(I::SettingsLockWindowSizeDesc);
    } else if (vm.settings_page==8) {
        section(I::SettingsSecIntegration);
        l.startup_row[2]=toggle_row(I::SettingsDefaultManagerDesc);
        l.explorer_takeover_row=toggle_row(I::SettingsExplorerTakeoverDesc);
        l.file_dialog_bridge_row=toggle_row(I::SettingsFileDialogBridgeDesc);
        l.file_dialog_takeover_row=toggle_row(I::SettingsFileDialogTakeoverDesc);
        if(!vm.settings_system_pending && !vm.settings_system_status.empty())
            l.system_status=row((SettingsCaptionHeight(vm.settings_system_status, right-left-70*scale,
                scale, painter)+2*kSettingsRowPaddingDip*scale)/scale);
        section(I::SettingsSecStartupTray);
        l.startup_row[0]=toggle_row(I::SettingsLaunchDesc);
        l.startup_row[1]=toggle_row(I::SettingsKeepRunningDesc);
        section(I::ConfigurationLocation);
        l.configuration_path=row(152);
        const l10n::StringId config_labels[] = {l10n::StringId::OpenLocation, l10n::StringId::ChangeLocation};
        const float config_bottom = LayoutSettingsActions(left+16*scale, right-16*scale,
            l.configuration_path.top+108*scale, scale, config_labels, 2, l.configuration_action, painter);
        y = std::max(y, config_bottom+4*scale);
        l.configuration_path.bottom = y;
        l.category_rows.back() = l.configuration_path;
        y += 12*scale;
        l.footer = D2D1::RectF(left, y, right, y+44*scale);
        y = l.footer.bottom;
        section(I::SettingsTransfer);
        const float transfer_left = left + 16.0f * scale;
        const float transfer_right = right - 16.0f * scale;
        const float transfer_caption = SettingsCaptionHeight(vm.settings_transfer_status,
            transfer_right - transfer_left, scale, painter);
        l.transfer_description = D2D1::RectF(transfer_left, y + 12.0f * scale,
            transfer_right, y + 12.0f * scale + transfer_caption);
        const auto export_text = l10n::Get(I::ExportSettingsTitle) + L"…";
        const auto import_text = l10n::Get(I::ImportSettingsTitle) + L"…";
        const std::wstring_view transfer_labels[] = {export_text, import_text, l10n::Get(I::RestartNow)};
        const float transfer_bottom = LayoutSettingsActions(transfer_left, transfer_right,
            l.transfer_description.bottom + 16*scale, scale, transfer_labels, 2 + static_cast<int>(vm.settings_transfer_pending), l.transfer_action, painter);
        l.transfer_card = D2D1::RectF(left, y, right, transfer_bottom + 8*scale);
        y = l.transfer_card.bottom;
        l.category_rows.push_back(l.transfer_card);
    } else if (vm.settings_page==9) {
        section(I::TerminalPanel);
        l.terminal_shell_card=row(narrow ? 98.0f : 64.0f);
        l.terminal_shell_choice=choice(l.terminal_shell_card,224);
        l.terminal_font_card=row(narrow ? 86.0f : 56.0f);
        l.terminal_font_choice=choice(l.terminal_font_card,224);
        l.terminal_size_card=row(narrow ? 86.0f : 56.0f);
        l.terminal_size_choice=choice(l.terminal_size_card,112);
        l.terminal_follow_row=toggle_row(I::TerminalFollowDirectoryDesc);
        section(I::SettingsSecStaging);
        l.staging_tray_row=toggle_row(I::SettingsStagingTrayDesc);
        l.text_compare_row=toggle_row(I::SettingsTextCompareDesc);
        section(I::SettingsSecChanges);
        l.change_tracking_row=toggle_row(I::SettingsChangeTrackingDesc);
        l.change_days_row=row(narrow ? 98.0f : 64.0f); segments(l.change_days_row,l.change_days,3,282);
    }
    end_group();
    y+=16*scale;
    return y;
}

float LayoutSettingsContent(SettingsLayout& l, const WindowViewModel& vm, float scale,
                           float y, const fluent::Painter* painter) {
    const float left=l.content.left+20*scale,right=l.content.right-20*scale;
    auto row=[&](float h) { auto r=D2D1::RectF(left,y,right,y+h*scale);y=r.bottom;return r; };
    y+=14*scale; l.section[1]=row(28);
    if(vm.settings_content_folders.empty()) l.content_empty=row(84);
    else if (!vm.settings_content_instant) {
        auto r=row(52);
        const float bw=painter ? painter->MeasureButtonWidth(l10n::Get(vm.settings_content_paused ? l10n::StringId::ContentIndexResume : l10n::StringId::ContentIndexPause)) : 150*scale;
        l.content_pause=D2D1::RectF(left+16*scale,r.top+10*scale,left+16*scale+bw,r.bottom-10*scale);
    }
    const bool narrow = right - left < 560*scale;
    l.content_options = row(narrow ? 108.0f : kSettingsRowMinDip);
    l.content_encoding_choice = SettingsChoiceBounds(l.content_options, 192, scale, narrow);
    if(!vm.settings_content_instant && !vm.settings_content_folders.empty()) l.content_rebuild=row(64);
    l.group[1]=D2D1::RectF(left,l.section[1].bottom,right,y);
    y+=24*scale;
    return y;
}
