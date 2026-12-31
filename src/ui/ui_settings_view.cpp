// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// ui_settings_view.cpp — Settings page layout and painting.
#include "ui_renderer.h"
#include "ui_renderer_internal.h"
#include "../common/localization.h"
#include "tab_shape.h"
#include "typography.h"
#include "../common/resource_ids.h"
#include "../model/places.h"
#include "../common/text_format.h"
#include <windowsx.h>
#include <d2d1effects.h>
#include <shlwapi.h>
#include <algorithm>
#include <cmath>
#include <cwchar>
#include <cwctype>
#include <string_view>

namespace pulse::ui {

static fluent::ScrollbarSpec SettingsScrollbar(const SettingsLayout& lay, float offset, float scale) {
    fluent::ScrollbarSpec bar;
    bar.viewport = D2D1::RectF(lay.content.right - 12 * scale, lay.content.top,
                               lay.content.right - 4 * scale, lay.content.bottom);
    bar.offset = offset;
    bar.viewport_extent = lay.content.bottom - lay.content.top;
    bar.content_extent = lay.content_h;
    bar.expand_progress = 1.0f;
    return bar;
}

void MainRenderer::DrawSettingsButton(const WindowViewModel& vm, fluent::ButtonSpec spec) {
    spec.state.pressed = spec.state.enabled && SettingsPressed(vm, spec.bounds);
    painter_.DrawButton(spec);
}

void MainRenderer::DrawSettingsSegment(const WindowViewModel& vm, fluent::SegmentedItemSpec spec) {
    spec.state.pressed = spec.state.enabled && SettingsPressed(vm, spec.bounds);
    painter_.DrawSegmentedItem(spec);
}

void MainRenderer::DrawSettings(const WindowViewModel& vm, const D2D1_RECT_F& rect, const Theme& theme) {
    ID2D1DeviceContext* dc = compositor_->Dc();
    if (vm.settings_page == 1) DisclosureProgress(L"settings-maintenance", (vm.settings_expanded & 2u) != 0);
    const SettingsLayout lay = MakeSettingsLayout(vm, rect, scale_, title_bar_height_,
                                                  status_height_, &painter_, EffectiveSidebarWidth(rect.right), false, MaintenanceProgress(vm));
    const auto panel_fill = UsesNativeMica(vm) ? NativeMicaPaneFill(vm) : vm.dark && !IsHighContrast()
        ? WithAlpha(HexColor(0xFFFFFF), vm.background_image.empty() ? 0.045f : 0.09f)
        : WithAlpha(theme.surface_sheet, std::max(sheet_alpha_, 0.25f));
    MakeBrush(dc, panel_fill, brFillInput_);
    const auto panel = D2D1::RoundedRect(lay.body, 8*scale_, 8*scale_);
    dc->FillRoundedRectangle(panel, brFillInput_.get());
    MakeBrush(dc, theme.stroke_card, brStrokeCard_);
    dc->DrawRoundedRectangle(panel, brStrokeCard_.get(), 1.0f);

    const bool compact_nav = lay.nav.right - lay.nav.left < 100*scale_;
    MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
    FillRect(dc, brStrokeDivider_.get(), lay.nav.left+16*scale_, lay.nav_row[3].top-12*scale_,
        lay.nav.right-lay.nav.left-32*scale_, 1);
    if (!compact_nav && lay.nav_row[3].bottom+4*scale_<=lay.nav.bottom-40*scale_) painter_.DrawText(L"Pulse " + vm.settings_version,
        D2D1::RectF(lay.nav.left+20*scale_,lay.nav.bottom-40*scale_,lay.nav.right-12*scale_,lay.nav.bottom-16*scale_),
        compositor_->SmallFormat(),theme.text_secondary);

    static constexpr const wchar_t* kNavIcon[] = {
        L"\xE790", kIconSearch, kIconSettings, kIconInfo, kIconCopy, kIconSettings,
        L"\xED25", L"\xE737", L"\xE7E8", L"\xE8DE", L"\xE765", L"\xE8B7", L"\xE71B", L"\xE73E"
    };
    static constexpr l10n::StringId nav_groups[] = {l10n::StringId::SettingsNavPersonal,
        l10n::StringId::SettingsNavBrowse,l10n::StringId::SettingsNavSystem,
        l10n::StringId::SettingsNavFeatures,l10n::StringId::SettingsNavTools};
    for(int i=0;i<5;++i) if(lay.nav_group_label[i].bottom>lay.nav_group_label[i].top)
        painter_.DrawText(l10n::Get(nav_groups[i]),lay.nav_group_label[i],compositor_->SmallFormat(),theme.text_secondary);
    const int sidebar_page = SettingsSidebarPage(vm.settings_page);
    const bool animate = motion_enabled_ && !IsHighContrast();
    D2D1_RECT_F selection_bounds{};
    float selection_weight = 0;
    for (int i = 0; i < kSettingsNavCount; ++i) {
        if (i == 5) continue;
        auto& selection = settings_nav_tracks_[i];
        selection.Tick(sidebar_page == i, settings_switch_now_, animate, 180);
        surface_animating_ |= selection.Pending();
        const auto& row = lay.nav_row[i];
        selection_bounds.left += row.left * selection.value;
        selection_bounds.top += row.top * selection.value;
        selection_bounds.right += row.right * selection.value;
        selection_bounds.bottom += row.bottom * selection.value;
        selection_weight += selection.value;
    }
    if (selection_weight > 0) {
        selection_bounds.left /= selection_weight;
        selection_bounds.top /= selection_weight;
        selection_bounds.right /= selection_weight;
        selection_bounds.bottom /= selection_weight;
        // One moving shape owns both the selected fill and its accent marker.
        MakeBrush(dc, theme.fill_selected, brFillSelected_);
        FillRoundedRect(dc, brFillSelected_.get(), selection_bounds.left, selection_bounds.top,
            selection_bounds.right - selection_bounds.left,
            selection_bounds.bottom - selection_bounds.top, 6 * scale_);
        MakeBrush(dc, theme.accent, brAccent_);
        FillRoundedRect(dc, brAccent_.get(), selection_bounds.left, selection_bounds.top + 8 * scale_,
            3 * scale_, std::max(0.0f, selection_bounds.bottom - selection_bounds.top - 16 * scale_),
            1.5f * scale_);
    }
    for (int i = 0; i < kSettingsNavCount; ++i) {
        if(i==5) continue;
        const bool active = sidebar_page == i;
        const bool hovered = IsHovered(vm, HitTestResult::SettingsNav, i);
        const auto& rc = lay.nav_row[i];
        auto& selection = settings_nav_tracks_[i];
        const float hot = HoverOpacity(L"settings-nav:" + std::to_wstring(i), hovered);
        if (!active && hot > 0) {
            auto fill = theme.fill_hover;
            fill.a *= hot;
            MakeBrush(dc, fill, brFillSelected_);
            FillRoundedRect(dc, brFillSelected_.get(), rc.left, rc.top,
                            rc.right - rc.left, rc.bottom - rc.top, 6.0f * scale_);
        }
        const bool highlighted = IsHighContrast() && (active || hovered);
        DrawIconText(rc.left + (compact_nav ? 13.0f : 12.0f) * scale_, rc.top, 22.0f * scale_, rc.bottom - rc.top,
                     kNavIcon[i], L"*", highlighted ? theme.text_selected :
                         BlendOver(WithAlpha(theme.accent_ink, selection.value), theme.text_secondary), 0.85f);
        MakeBrush(dc, highlighted ? theme.text_selected : theme.text, brText_);
        if (!compact_nav) DrawTextRect(dc, compositor_->TextFormat(), brText_.get(), SettingsPageTitle(i),
                     rc.left + 42.0f * scale_, rc.top, rc.right - rc.left - 48.0f * scale_,
                     rc.bottom - rc.top);
    }

    settings_content_surface_.Paint(dc, lay.content, std::to_wstring(vm.settings_page), true,
        settings_switch_now_, animate, 6 * scale_, 170, [&] {
    dc->PushAxisAlignedClip(lay.content, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float pad = 20.0f * scale_;
    const float origin = lay.content_origin;

    MakeBrush(dc, theme.text, brText_);
    const auto title = SettingsPageTitle(sidebar_page);
    ComPtr<IDWriteTextFormat> title_format;
    typography::CreateTextFormat(compositor_->DwriteFactory(),
        {typography::FontRole::Display, 22*scale_, DWRITE_FONT_WEIGHT_NORMAL}, &title_format);
    if (title_format.get()) {
        title_format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        title_format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        // Outline rendering avoids embedded bitmap strikes at display sizes.
        ComPtr<IDWriteRenderingParams> previous;
        ComPtr<IDWriteRenderingParams2> smooth;
        dc->GetTextRenderingParams(&previous);
        const auto aa = dc->GetTextAntialiasMode();
        if (previous.get() && SUCCEEDED(compositor_->DwriteFactory()->CreateCustomRenderingParams(
                previous->GetGamma(), previous->GetEnhancedContrast(), 0.0f, 0.0f,
                DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_OUTLINE,
                DWRITE_GRID_FIT_MODE_DISABLED, &smooth))) {
            dc->SetTextRenderingParams(smooth.get());
        }
        dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        const auto title_bounds = D2D1::RectF(lay.content.left+pad,origin+pad,
            lay.content.right-pad,origin+pad+40*scale_);
        if (typography::UseLumaTextForUi())
            painter_.DrawText(title, title_bounds, title_format.get(), theme.text);
        else
            painter_.DrawTextNative(title, title_bounds, title_format.get(), theme.text);
        dc->SetTextAntialiasMode(aa);
        dc->SetTextRenderingParams(previous.get());
    }

    if (lay.shortcut_global_error.bottom > lay.shortcut_global_error.top)
        painter_.DrawWrappedCaption(vm.settings_global_search_error,
            D2D1::Point2F(lay.shortcut_global_error.left, lay.shortcut_global_error.top),
            lay.shortcut_global_error.right - lay.shortcut_global_error.left, theme.text_secondary);
    if (IsSettingsCategory(vm.settings_page)) {
        DrawSettingsCore(vm, rect, theme);
    } else if (vm.settings_page == 11) {
        DrawSettingsHomeQuickAccess(vm, rect, theme);
    } else if (vm.settings_page == 13) {
        using l10n::Pick;
        for (int i = 0; i < 2; ++i) {
            const auto& card = lay.checks[i];
            const auto& form = vm.settings_file_check[i];
            painter_.FillRoundedRect(card.bounds, 8 * scale_, vm.dark && !IsHighContrast() ? theme.fill_input : theme.surface_card);
            painter_.StrokeRoundedRect(card.bounds, 8 * scale_, theme.stroke_card);
            const bool compact = card.title.right - card.title.left < 240 * scale_;
            painter_.DrawText(i ? Pick(L"校验文件", L"Verify file") :
                compact ? Pick(L"生成", L"Generate") : Pick(L"生成哈希与签名", L"Generate hashes and signatures"),
                card.title, compositor_->HeaderFormat(), theme.text);
            const auto control = [&](int action) {
                fluent::ControlState state{};
                state.enabled = form.Enabled(action, i);
                state.hovered = state.enabled && IsHovered(vm, HitTestResult::SettingsFileCheck, action, i);
                return state;
            };
            const auto button = [&](int action, std::wstring_view label) {
                DrawSettingsButton(vm, {card.actions[action], label, {},
                    action == CheckRun ? fluent::ButtonKind::Primary : fluent::ButtonKind::Standard, control(action)});
            };
            {
                painter_.DrawText(Pick(L"哈希类型", L"Hash algorithm"), card.algorithm_label, compositor_->TextFormat(), theme.text);
                const auto algorithm = i && form.reference.find_first_of(L"\\/:.") != std::wstring::npos ?
                    Pick(L"自动识别", L"Automatic") : kCheckAlgorithms[form.algorithm];
                fluent::ButtonSpec choice{card.actions[CheckAlgorithm], algorithm, {},
                    fluent::ButtonKind::Standard, control(CheckAlgorithm)};
                choice.drop_down = true;
                DrawSettingsButton(vm, choice);
            }
            for (int path = 0; path < 2; ++path) {
                const auto label = !path ? Pick(L"选择文件", L"File") :
                    !i ? Pick(L"签名保存位置", L"Signature path") :
                    compact ? Pick(L"哈希值或文件", L"Hash or file") :
                    Pick(L"哈希值、校验文件或签名", L"Hash value, checksum file or signature");
                painter_.DrawText(label, card.path_label[path], compositor_->TextFormat(), theme.text);
                const int field = path ? CheckReferencePath : CheckFilePath;
                fluent::TextFieldSpec edit{};
                edit.bounds = card.actions[field];
                edit.text = path ? form.reference : form.file;
                edit.state = control(field);
                edit.state.focused = form.focused_path == path;
                painter_.DrawTextField(edit);
                button(path ? CheckReference : CheckFile, l10n::Get(l10n::StringId::DupBrowse));
            }
            const auto reveal = [&](D2D1_RECT_F bounds, float progress, auto draw) {
                if (progress <= 0 || bounds.bottom <= bounds.top) return;
                if (progress < 1) {
                    dc->PushAxisAlignedClip(bounds, D2D1_ANTIALIAS_MODE_ALIASED);
                    dc->PushLayer(D2D1::LayerParameters1(bounds, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                        D2D1::IdentityMatrix(), progress), nullptr);
                }
                draw();
                if (progress < 1) {
                    dc->PopLayer();
                    dc->PopAxisAlignedClip();
                }
            };
            reveal(card.hash, form.hash_progress, [&] {
                painter_.DrawWrappedCode(form.DisplayHash(), D2D1::Point2F(card.hash.left, card.hash.top),
                    card.hash.right - card.hash.left, theme.text);
            });
            reveal(card.status, form.status_progress, [&] {
                painter_.DrawWrappedCaption(form.DisplayStatus(), D2D1::Point2F(card.status.left, card.status.top),
                    card.status.right - card.status.left, theme.text);
            });
            if (!i) {
                if (!form.DisplayHash().empty()) {
                    auto bounds = card.bounds;
                    bounds.top = std::max(card.status.bottom, card.hash.bottom);
                    reveal(bounds, form.hash_progress, [&] {
                        button(CheckCopy, Pick(L"复制哈希", L"Copy hash"));
                        button(CheckSave, Pick(L"保存哈希…", L"Save hash…"));
                    });
                }
                button(CheckSign, Pick(L"生成签名", L"Sign file"));
            }
            if (form.busy) button(CheckCancel, Pick(L"取消", L"Cancel"));
            else button(CheckRun, i ? Pick(L"开始校验", L"Verify") : Pick(L"计算哈希", L"Hash file"));
        }
    } else if (vm.settings_page == 12) {
        using I = l10n::StringId;
        for (int card = 0; card < LinkCardCount; ++card) {
            const auto& c = lay.link_cards[card];
            const bool migrate = card == LinkMigrationCard;
            const auto& form = vm.settings_link_creation[card];
            painter_.FillRoundedRect(c.bounds, 8 * scale_, vm.dark && !IsHighContrast() ? theme.fill_input : theme.surface_card);
            painter_.StrokeRoundedRect(c.bounds, 8 * scale_, theme.stroke_card);
            const auto label = [&](std::wstring_view value, D2D1_RECT_F bounds) {
                painter_.DrawText(value, bounds, compositor_->TextFormat(), theme.text);
            };
            const auto control_state = [&](int index) {
                fluent::ControlState state{};
                state.enabled = !form.pending;
                state.hovered = state.enabled && IsHovered(vm, HitTestResult::SettingsCreateLink, index, card);
                return state;
            };
            if (migrate) painter_.DrawText(LinkActionLabel(card), c.title, compositor_->HeaderFormat(), theme.text);
            else painter_.DrawText(l10n::Pick(L"仅创建链接", L"Create link only"), c.title, compositor_->HeaderFormat(), theme.text);
            if (!migrate) {
                label(l10n::Pick(L"链接类型", L"Link type"), lay.link_type_label);
                fluent::ButtonSpec type{lay.link_type, LinkCreationTypes()[form.type],
                    {}, fluent::ButtonKind::Standard, control_state(LinkTypeChoice)};
                type.drop_down = true;
                DrawSettingsButton(vm, type);
            }
            const wchar_t* labels[] = {
                migrate ? l10n::Pick(L"源文件或文件夹", L"Source file or folder") : l10n::Pick(L"目标路径", L"Target path"),
                migrate ? l10n::Pick(L"目标文件夹", L"Destination folder") :
                    l10n::Pick(L"新链接路径（包含名称）", L"New link path (including name)")};
            for (int path = 0; path < 2; ++path) {
                label(labels[path], c.path_label[path]);
                fluent::TextFieldSpec edit{};
                edit.bounds = c.path[path];
                edit.text = form.paths[path];
                edit.state = control_state(LinkTargetPath + path);
                edit.state.focused = form.focused_path == path;
                painter_.DrawTextField(edit);
                const bool source = migrate && path == 0;
                DrawSettingsButton(vm, {c.browse[path], source ? LinkBrowseFileTitle() : l10n::Get(I::DupBrowse).c_str(), {},
                    fluent::ButtonKind::Standard, control_state(LinkBrowseTarget + path)});
                if (source) DrawSettingsButton(vm, {lay.link_source_folder, LinkBrowseFolderTitle(), {},
                    fluent::ButtonKind::Standard, control_state(LinkBrowseSourceFolder)});
            }
            const auto& hint = c.hint;
            painter_.DrawWrappedCaption(migrate ? LinkMigrationDescription() : LinkTargetPathHint(), D2D1::Point2F(hint.left, hint.top),
                hint.right - hint.left, theme.text_secondary);
            auto submit = control_state(LinkCreate);
            submit.enabled = form.ready;
            DrawSettingsButton(vm, {c.action, LinkActionLabel(card), {}, fluent::ButtonKind::Primary, submit});
            if (!form.status.empty()) {
                const auto& status = c.status;
                painter_.DrawWrappedCaption(form.status, D2D1::Point2F(status.left, status.top), status.right - status.left,
                    form.error && !IsHighContrast() ? theme.danger : theme.text_secondary);
            }
        }
    } else if (vm.settings_page == 10) {
        auto card = [&](D2D1_RECT_F bounds) {
            painter_.FillRoundedRect(bounds, 8 * scale_, vm.dark && !IsHighContrast() ? theme.fill_input : theme.surface_card);
            painter_.StrokeRoundedRect(bounds, 8 * scale_, theme.stroke_card);
        };
        auto button = [&](D2D1_RECT_F bounds, const std::wstring& label, int action,
                          int command = -1, bool enabled = true, const wchar_t* glyph = L"", bool mouse = false) {
            fluent::ButtonSpec spec;
            spec.bounds = bounds; spec.text = label; spec.glyph = glyph;
            spec.drop_down = action == ShortcutEdit && mouse;
            spec.state.enabled = enabled;
            spec.state.hovered = enabled && IsHovered(vm, HitTestResult::SettingsShortcut, action, command);
            DrawSettingsButton(vm, spec);
        };
        fluent::TextFieldSpec search{};
        search.bounds = lay.shortcut_search;
        search.text = vm.settings_shortcut_filter;
        search.placeholder = l10n::Pick(L"搜索快捷键", L"Find shortcuts");
        search.state.focused = vm.settings_shortcut_filter_focused;
        search.state.hovered = IsHovered(vm, HitTestResult::SettingsShortcut, ShortcutFilter);
        search.suppress_text = search.state.focused && !SettingsContentTransitionPending();
        painter_.DrawTextField(search);
        button(lay.shortcut_clear, L"", ShortcutClearFilter, -1, !vm.settings_shortcut_filter.empty(), L"\xE711");
        button(lay.shortcut_reset_all, l10n::Pick(L"恢复全部快捷键…", L"Reset all shortcuts…"), ShortcutResetAll);
        card(lay.global_search_row);
        const bool global_stacked = lay.global_search_hotkey_button.left < lay.global_search_row.left + 100 * scale_;
        const auto global_title = D2D1::RectF(lay.global_search_row.left + 16 * scale_,
            global_stacked ? lay.global_search_row.top + 12 * scale_ : lay.global_search_hotkey_button.top,
            global_stacked ? lay.global_search_row.right - 16 * scale_ : lay.global_search_hotkey_button.left - 12 * scale_,
            global_stacked ? lay.global_search_row.top + 40 * scale_ : lay.global_search_hotkey_button.bottom);
        painter_.DrawText(l10n::Get(l10n::StringId::GlobalSearchHotkey), global_title, compositor_->TextFormat(), theme.text);
        fluent::ButtonSpec global;
        global.bounds = lay.global_search_hotkey_button;
        global.text = vm.settings_global_search_capturing ? l10n::Get(l10n::StringId::GlobalSearchRecording) : vm.settings_global_search_hotkey;
        global.state.hovered = IsHovered(vm, HitTestResult::SettingsGlobalSearchHotkey);
        DrawSettingsButton(vm, global);
        for (size_t i = 0; i < lay.shortcut_rows.size() && i < vm.settings_shortcuts.size(); ++i) {
            const auto& row = vm.settings_shortcuts[i];
            const auto& geometry = lay.shortcut_rows[i];
            if (geometry.group.bottom > geometry.group.top)
                painter_.DrawText(row.group, geometry.group, compositor_->HeaderFormat(), theme.text_secondary);
            if (!VisibleInContent(geometry.card, lay.content, 0)) continue;
            card(geometry.card);
            const auto row_title = FitEndEllipsis(row.title, std::max(0.0f, geometry.title.right - geometry.title.left),
                [&](const std::wstring& value) { return CellTextWidth(value); });
            painter_.DrawText(row_title, geometry.title, compositor_->TextFormat(), theme.text);
            button(geometry.binding, row.recording ? l10n::Get(l10n::StringId::GlobalSearchRecording) : row.binding.empty() ? std::wstring(l10n::Pick(L"未设置", L"Unassigned")) : row.binding,
                ShortcutEdit, row.command, true, L"", row.mouse);
            button(geometry.remove, L"", ShortcutRemove, row.command, !row.binding.empty(), L"\xE74D");
            button(geometry.reset, L"", ShortcutReset, row.command, row.customized, L"\xE72C");
        }
        if (vm.settings_shortcuts.empty()) painter_.DrawText(l10n::Get(l10n::StringId::SettingsNoMatches),
            lay.shortcut_empty, compositor_->TextFormat(), theme.text_secondary);
    } else if (vm.settings_page == 1) {
        auto draw_card = [&](const D2D1_RECT_F& card) {
            MakeBrush(dc, (vm.dark && !IsHighContrast() ? theme.fill_input : WithAlpha(theme.surface_card, std::max(card_alpha_, 0.65f))), brFillInput_);
            FillRoundedRect(dc, brFillInput_.get(), card.left, card.top,
                            card.right - card.left, card.bottom - card.top, 8.0f * scale_);
            MakeBrush(dc, theme.stroke_card, brStrokeCard_);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f * scale_, 8.0f * scale_),
                                     brStrokeCard_.get(), 1.0f);
        };
        DrawSettingsCore(vm, rect, theme);
        if (lay.maintenance_clip.bottom > lay.maintenance_clip.top) {
        dc->PushAxisAlignedClip(lay.maintenance_clip, D2D1_ANTIALIAS_MODE_ALIASED);
        fluent::InfoBarSpec info;
        info.bounds = lay.index_info;
        info.title = pulse::l10n::Get((vm.settings_index_service || vm.settings_index_installed)
            ? pulse::l10n::StringId::SettingsFullIndex
            : pulse::l10n::StringId::SettingsUserIndex);
        info.message = vm.settings_index_service
            ? pulse::l10n::Get(pulse::l10n::StringId::SettingsFullIndexDesc)
            : pulse::l10n::Get(vm.settings_index_installed
                ? pulse::l10n::StringId::SettingsServiceWaiting
                : pulse::l10n::StringId::SettingsUserIndexDesc);
        info.kind = vm.settings_index_error.empty() ? fluent::InfoBarKind::Informational
                                                     : fluent::InfoBarKind::Error;
        if (!vm.settings_index_error.empty()) info.message = vm.settings_index_error;
        else if (vm.settings_index_migrating)
            info.message = pulse::l10n::Get(pulse::l10n::StringId::IndexMigratingShort);
        info.show_close = false;
        painter_.DrawInfoBar(info);


        draw_card(lay.index_status);
        MakeBrush(dc, theme.text, brText_);
        DrawTextRect(dc, compositor_->TextFormat(), brText_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::IndexStatus),
                     lay.index_status.left + 16.0f * scale_, lay.index_status.top + 12.0f * scale_,
                     lay.index_status.right - lay.index_status.left - 32.0f * scale_, 22.0f * scale_);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), vm.settings_index_status,
                     lay.index_status.left + 16.0f * scale_, lay.index_status.top + 40.0f * scale_,
                     lay.index_status.right - lay.index_status.left - 32.0f * scale_, 24.0f * scale_);

        draw_card(lay.index_path);
        MakeBrush(dc, theme.text, brText_);
        DrawTextRect(dc, compositor_->TextFormat(), brText_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::IndexLocation),
                     lay.index_path.left + 16.0f * scale_, lay.index_path.top + 8.0f * scale_,
                     100.0f * scale_, 22.0f * scale_);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), vm.settings_index_path,
                     lay.index_path.left + 16.0f * scale_, lay.index_path.top + 32.0f * scale_,
                     lay.index_path.right - lay.index_path.left - 32.0f * scale_,
                     20.0f * scale_);
        const auto storage_status_bounds = D2D1::RectF(lay.index_path.left + 16.0f * scale_, lay.index_path.top + 56.0f * scale_,
                                                       lay.index_path.right - 16.0f * scale_, lay.index_path.top + 92.0f * scale_);
        dc->PushAxisAlignedClip(storage_status_bounds,D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const auto& storage_status = vm.settings_index_storage_status.empty() && !vm.settings_index_service && !vm.settings_index_installed
            ? l10n::Get(l10n::StringId::StorageRestartDescription) : vm.settings_index_storage_status;
        painter_.DrawWrappedCaption(storage_status,D2D1::Point2F(storage_status_bounds.left,storage_status_bounds.top),
                                    storage_status_bounds.right-storage_status_bounds.left,theme.text_secondary);
        dc->PopAxisAlignedClip();
        const std::wstring actions[] = {
            pulse::l10n::Get(pulse::l10n::StringId::Rebuild),
            pulse::l10n::Get(pulse::l10n::StringId::OpenLocation),
            pulse::l10n::Get(pulse::l10n::StringId::ChangeLocation),
            pulse::l10n::Get(pulse::l10n::StringId::InstallService),
        };
        for (int i = 0; i < ((vm.settings_index_service || vm.settings_index_installed) ? 3 : 4); ++i) {
            fluent::ControlState st{};
            st.enabled = (i != 0 || vm.settings_index_service) && (!vm.settings_index_migrating || i == 1);
            st.hovered = st.enabled && IsHovered(vm, HitTestResult::SettingsIndexAction, i);
            DrawSettingsButton(vm, { lay.index_action[i], actions[i], {},
                                  i == 2 ? fluent::ButtonKind::Primary : fluent::ButtonKind::Standard,
                                  st });
        }

        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        const float header_y = lay.index_volume_rows.empty()
            ? lay.index_path.bottom + 18.0f * scale_
            : lay.index_volume_rows.front().top - 30.0f * scale_;
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::LocalDrives),
                     lay.content.left + pad, header_y, 200.0f * scale_, 22.0f * scale_);
        for (size_t i = 0; i < vm.settings_index_volumes.size() && i < lay.index_volume_rows.size(); ++i) {
            const auto& volume = vm.settings_index_volumes[i];
            const auto& row = lay.index_volume_rows[i];
            auto background = row;
            background.top += 2*scale_; background.bottom -= 2*scale_;
            draw_card(background);
            if (IsHovered(vm, HitTestResult::SettingsIndexVolume, static_cast<int>(i))) {
                MakeBrush(dc, theme.fill_hover, brFillHover_);
                FillRoundedRect(dc, brFillHover_.get(), row.left, row.top,
                                row.right - row.left, row.bottom - row.top, 6.0f * scale_);
            }
            fluent::ControlState check{};
            check.checked = volume.checked;
            check.enabled = volume.enabled && !volume.pending;
            check.hovered = IsHovered(vm, HitTestResult::SettingsIndexVolume, static_cast<int>(i));
            painter_.DrawCheckBox(D2D1::RectF(row.left + 12.0f * scale_, row.top,
                                              row.left + 44.0f * scale_, row.bottom), L"", check);
            const float badge_h = 22.0f * scale_;
            const float badge_w = volume.state.empty() ? 0.0f
                : (std::min)(painter_.MeasureBadgeWidth(volume.state), 148.0f * scale_);
            const float text_w = (std::max)(40.0f * scale_,
                row.right - row.left - 60.0f * scale_ - (badge_w > 0 ? badge_w + 16.0f * scale_ : 0));
            MakeBrush(dc, check.enabled ? theme.text : theme.text_disabled, brText_);
            DrawTextRect(dc, compositor_->TextFormat(), brText_.get(), volume.title,
                         row.left + 48.0f * scale_, row.top + 6.0f * scale_,
                         text_w, 22.0f * scale_);
            MakeBrush(dc, theme.text_secondary, brTextSecondary_);
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), volume.detail,
                         row.left + 48.0f * scale_, row.top + 30.0f * scale_,
                         text_w, 18.0f * scale_);
            if (badge_w > 0.0f) {
                const float badge_x = row.right - 12.0f * scale_ - badge_w;
                const float badge_y = row.top + ((row.bottom - row.top) - badge_h) * 0.5f;
                painter_.DrawBadge({ D2D1::RectF(badge_x, badge_y,
                                                 badge_x + badge_w, badge_y + badge_h),
                                     volume.state, volume.badge_kind });
            }
            MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
            FillRect(dc, brStrokeDivider_.get(), row.left + 12.0f * scale_, row.bottom - 1.0f,
                     row.right - row.left - 24.0f * scale_, 1.0f);
        }

        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::Exclusions),
                     lay.content.left + pad, lay.index_exclude_action.top + 5.0f * scale_,
                     160.0f * scale_, 22.0f * scale_);
        fluent::ControlState add_exclude{};
        add_exclude.enabled = vm.settings_index_service;
        add_exclude.hovered = add_exclude.enabled &&
            IsHovered(vm, HitTestResult::SettingsIndexExcludeAction, 0);
        DrawSettingsButton(vm, { lay.index_exclude_action,
                              pulse::l10n::Get(pulse::l10n::StringId::AddFolder), {},
                              fluent::ButtonKind::Primary, add_exclude });
        if (vm.settings_index_excluded_paths.empty() &&
            lay.index_exclude_empty.bottom > lay.index_exclude_empty.top) {
            draw_card(lay.index_exclude_empty);
            const float art_top = lay.index_exclude_empty.top + 8.0f * scale_;
            const float art_bottom = lay.index_exclude_empty.bottom - 48.0f * scale_;
            const D2D1_RECT_F art = D2D1::RectF(lay.index_exclude_empty.left + 16.0f * scale_,
                                                art_top,
                                                lay.index_exclude_empty.right - 16.0f * scale_,
                                                art_bottom);
            const float svg_opacity = theme.bg.r > 0.5f ? 0.68f : 1.0f;
            if (!DrawExcludeEmptySvg(art, svg_opacity)) {
                fluent::EmptyStateSpec fallback;
                fallback.bounds = art;
                fallback.glyph = L"\xE738";
                fallback.title = pulse::l10n::Get(pulse::l10n::StringId::NoExcludedFolders);
                painter_.DrawEmptyState(fallback);
            } else {
                const D2D1_RECT_F caption = D2D1::RectF(
                    lay.index_exclude_empty.left + 16.0f * scale_,
                    art_bottom + 6.0f * scale_,
                    lay.index_exclude_empty.right - 16.0f * scale_,
                    lay.index_exclude_empty.bottom - 12.0f * scale_);
                painter_.DrawText(
                    pulse::l10n::Get(pulse::l10n::StringId::NoExcludedFoldersDesc),
                    caption, compositor_->SmallFormat(), theme.text_secondary,
                    fluent::HorizontalAlignment::Center);
            }
        }
        for (size_t i = 0; i < vm.settings_index_excluded_paths.size() &&
                           i < lay.index_exclude_rows.size() &&
                           i < lay.index_exclude_remove.size(); ++i) {
            const auto& row = lay.index_exclude_rows[i];
            auto background = row;
            background.top += 2*scale_; background.bottom -= 2*scale_;
            draw_card(background);
            const auto& remove_rc = lay.index_exclude_remove[i];
            if (IsHovered(vm, HitTestResult::SettingsIndexExcludeRemove, static_cast<int>(i))) {
                MakeBrush(dc, theme.fill_hover, brFillHover_);
                FillRoundedRect(dc, brFillHover_.get(), row.left, row.top,
                                row.right - row.left, row.bottom - row.top, 6.0f * scale_);
            }
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->SmallFormat(), brText_.get(),
                         vm.settings_index_excluded_paths[i],
                         row.left + 16.0f * scale_, row.top + 17.0f * scale_,
                         std::max(40.0f * scale_, remove_rc.left - 8.0f * scale_ -
                                  (row.left + 16.0f * scale_)), 22.0f * scale_);
            fluent::ControlState remove{};
            remove.enabled = vm.settings_index_service;
            remove.hovered = remove.enabled &&
                IsHovered(vm, HitTestResult::SettingsIndexExcludeRemove, static_cast<int>(i));
            DrawSettingsButton(vm, { remove_rc,
                                  pulse::l10n::Get(pulse::l10n::StringId::Remove), {},
                                  fluent::ButtonKind::Standard, remove });
        }

        const float network_header_y = lay.network_action[0].top + 5.0f * scale_;
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::ServerFolders),
                     lay.content.left + pad, network_header_y, 160.0f * scale_, 22.0f * scale_);
        const std::wstring network_actions[] = {
            pulse::l10n::Get(pulse::l10n::StringId::AddFolder),
            pulse::l10n::Get(pulse::l10n::StringId::Rescan),
        };
        for (int i = 0; i < 2; ++i) {
            fluent::ControlState state{};
            state.enabled = i == 0 || !vm.settings_network_roots.empty();
            state.hovered = state.enabled && IsHovered(vm, HitTestResult::SettingsNetworkAction, i);
            DrawSettingsButton(vm, { lay.network_action[i], network_actions[i], {},
                                  i == 0 ? fluent::ButtonKind::Primary : fluent::ButtonKind::Standard,
                                  state });
        }
        if (vm.settings_network_roots.empty()) {
            const float empty_y = lay.network_action[0].bottom + 10.0f * scale_;
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                         pulse::l10n::Get(pulse::l10n::StringId::NoServerFoldersDesc),
                         lay.content.left + pad, empty_y,
                         lay.content.right - lay.content.left - pad * 2, 22.0f * scale_);
        }
        for (size_t i = 0; i < vm.settings_network_roots.size() && i < lay.network_rows.size(); ++i) {
            const auto& network = vm.settings_network_roots[i];
            const auto& row = lay.network_rows[i];
            draw_card(row);
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->TextFormat(), brText_.get(), network.path,
                         row.left + 16.0f * scale_, row.top + 8.0f * scale_,
                         (std::max)(40.0f * scale_,
                                    (i < lay.network_remove.size()
                                         ? lay.network_remove[i].left - 8.0f * scale_
                                         : row.right - 12.0f * scale_) -
                                        (row.left + 16.0f * scale_)),
                         22.0f * scale_);
            MakeBrush(dc, network.online ? theme.text_secondary : theme.text_disabled,
                      brTextSecondary_);
            const std::wstring detail = network.detail.empty() ? network.state
                                                               : network.state + L"  " + network.detail;
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), detail,
                         row.left + 16.0f * scale_, row.top + 34.0f * scale_,
                         (std::max)(40.0f * scale_,
                                    (i < lay.network_remove.size()
                                         ? lay.network_remove[i].left - 8.0f * scale_
                                         : row.right - 12.0f * scale_) -
                                        (row.left + 16.0f * scale_)),
                         18.0f * scale_);
            fluent::ControlState remove{};
            remove.enabled = true;
            remove.hovered = remove.enabled &&
                IsHovered(vm, HitTestResult::SettingsNetworkRemove, static_cast<int>(i));
            DrawSettingsButton(vm, { lay.network_remove[i],
                                  pulse::l10n::Get(pulse::l10n::StringId::Remove), {},
                                  fluent::ButtonKind::Standard, remove });
        }
        dc->PopAxisAlignedClip();
        }
    } else if (vm.settings_page == 2) {
        DrawSettingsContext(vm,rect,theme);
    } else if (vm.settings_page == 5) {
        DrawSettingsSysCtx(vm,rect,theme);
    } else if (vm.settings_page == 3) {
        auto draw_card = [&](const D2D1_RECT_F& card) {
            MakeBrush(dc, (vm.dark && !IsHighContrast() ? theme.fill_input : WithAlpha(theme.surface_card, std::max(card_alpha_, 0.65f))), brFillInput_);
            FillRoundedRect(dc, brFillInput_.get(), card.left, card.top,
                            card.right - card.left, card.bottom - card.top, 8.0f * scale_);
            MakeBrush(dc, theme.stroke_card, brStrokeCard_);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f * scale_, 8.0f * scale_),
                                     brStrokeCard_.get(), 1.0f);
        };

        draw_card(lay.about_card);
        {
            const D2D1_RECT_F& card = lay.about_card;
            const float x0 = card.left + 16.0f * scale_;
            const float inner_w = card.right - card.left - 32.0f * scale_;
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->TextFormat(), brText_.get(),
                         pulse::l10n::Get(pulse::l10n::StringId::AboutPulse),
                         x0, card.top + 12.0f * scale_, inner_w, 24.0f * scale_);
            MakeBrush(dc, theme.text_secondary, brTextSecondary_);
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(),
                         pulse::l10n::Get(pulse::l10n::StringId::AboutTagline),
                         x0, card.top + 38.0f * scale_, inner_w, 20.0f * scale_);
            const auto& rows = vm.settings_about_rows;
            const bool two_columns = AboutTwoColumns(card.right - card.left, scale_);
            const size_t lines = AboutRowLines(vm, card.right - card.left, scale_);
            const float col_w = two_columns ? inner_w * 0.5f : inner_w;
            const float label_w = (std::min)(96.0f * scale_, col_w * 0.4f);
            const float value_w = (std::max)(0.0f, col_w - label_w - 12.0f * scale_);
            IDWriteTextFormat* small_fmt = compositor_->SmallFormat();
            const auto measure = [&](const std::wstring& t) {
                return MeasureTextWidth(compositor_->DwriteFactory(), small_fmt, t);
            };
            MakeBrush(dc, theme.text, brText_);
            for (size_t i = 0; lines > 0 && i < rows.size(); ++i) {
                const float col = two_columns ? static_cast<float>(i / lines) : 0.0f;
                const float row = static_cast<float>(two_columns ? i % lines : i);
                const float rx = x0 + col * col_w;
                const float ry = card.top + 66.0f * scale_ + row * kAboutRowDip * scale_;
                DrawTextRect(dc, small_fmt, brTextSecondary_.get(), rows[i].first,
                             rx, ry, label_w, 22.0f * scale_);
                DrawTextRect(dc, small_fmt, brText_.get(), FitEndEllipsis(rows[i].second, value_w, measure),
                             rx + label_w, ry, value_w, 22.0f * scale_);
            }
            static constexpr pulse::l10n::StringId kAboutActions[] = {
                pulse::l10n::StringId::AboutCopyInfo,
                pulse::l10n::StringId::AboutHomepage,
            };
            for (int i = 0; i < 2; ++i) {
                fluent::ControlState state{};
                state.enabled = true;
                state.hovered = IsHovered(vm, HitTestResult::SettingsAboutAction, i);
                DrawSettingsButton(vm, {lay.about_action[i], pulse::l10n::Get(kAboutActions[i]), {},
                                     fluent::ButtonKind::Standard, state});
            }
        }

        draw_card(lay.about_distribution_card);
        MakeBrush(dc, theme.text, brText_);
        DrawTextRect(dc, compositor_->TextFormat(), brText_.get(),
                     l10n::Get(l10n::StringId::AboutDistributionTitle),
                     lay.about_distribution_card.left + 16.0f * scale_,
                     lay.about_distribution_card.top + 12.0f * scale_,
                     lay.about_distribution_card.right - lay.about_distribution_card.left - 32.0f * scale_,
                     24.0f * scale_);
        painter_.DrawWrappedCaption(l10n::Get(l10n::StringId::AboutDistributionNotice),
            D2D1::Point2F(lay.about_distribution_notice.left, lay.about_distribution_notice.top),
            lay.about_distribution_notice.right - lay.about_distribution_notice.left, theme.text_secondary);
        fluent::ControlState upstream_state{};
        upstream_state.hovered = IsHovered(vm, HitTestResult::SettingsAboutAction, 2);
        DrawSettingsButton(vm, {lay.about_action[2], l10n::Get(l10n::StringId::AboutUpstream), {},
                             fluent::ButtonKind::Standard, upstream_state});

        draw_card(lay.diagnostics_card);
        MakeBrush(dc, theme.text, brText_);
        DrawTextRect(dc, compositor_->TextFormat(), brText_.get(),
                     pulse::l10n::Get(pulse::l10n::StringId::Diagnostics),
                     lay.diagnostics_card.left + 16.0f * scale_,
                     lay.diagnostics_card.top + 12.0f * scale_,
                     lay.diagnostics_card.right - lay.diagnostics_card.left - 32.0f * scale_,
                     22.0f * scale_);
        MakeBrush(dc, theme.text_secondary, brTextSecondary_);
        const std::wstring diagnostics_status = vm.settings_diagnostics_exporting
            ? pulse::l10n::Get(pulse::l10n::StringId::DiagnosticsExporting)
            : pulse::l10n::Get(pulse::l10n::StringId::DiagnosticsDesc);
        DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), diagnostics_status,
                     lay.diagnostics_card.left + 16.0f * scale_,
                     lay.diagnostics_card.top + 40.0f * scale_,
                     lay.diagnostics_card.right - lay.diagnostics_card.left - 32.0f * scale_,
                     42.0f * scale_);
        {
            const D2D1_RECT_F& row = lay.diagnostics_perf;
            const auto& description=l10n::Get(l10n::StringId::SettingsShowPerformanceDesc);
            const auto bounds=SettingsToggleBounds(row,description,scale_,&painter_);
            if (IsHovered(vm, HitTestResult::SettingsToggle, 4)) {
                MakeBrush(dc, theme.fill_hover, brFillHover_);
                FillRoundedRect(dc, brFillHover_.get(), row.left + 4.0f * scale_, row.top,
                                row.right - row.left - 8.0f * scale_, row.bottom - row.top,
                                4.0f * scale_);
            }
            DrawIconText(bounds.icon.left,bounds.icon.top,24*scale_,24*scale_,L"\xE946",L"",theme.text_secondary,0.85f);
            const auto performance_title=FitEndEllipsis(l10n::Get(l10n::StringId::SettingsShowPerformance),
                bounds.title.right-bounds.title.left,[&](const std::wstring& value) {
                    return MeasureTextWidth(compositor_->DwriteFactory(),compositor_->TextFormat(),value);
                });
            painter_.DrawText(performance_title,bounds.title,compositor_->TextFormat(),theme.text);
            painter_.DrawWrappedCaption(description,D2D1::Point2F(bounds.description.left,bounds.description.top),
                bounds.description.right-bounds.description.left,theme.text_secondary);
            fluent::ControlState st{};
            st.checked = vm.settings_show_performance;
            st.hovered = IsHovered(vm, HitTestResult::SettingsToggle, 4);
            DrawSettingsSwitch(vm, L"setting:4",D2D1::RectF(row.right - 60.0f * scale_,
                                            (row.top + row.bottom - 32.0f * scale_) * 0.5f,
                                            row.right - 16.0f * scale_,
                                            (row.top + row.bottom + 32.0f * scale_) * 0.5f),
                                st);
        }
        static constexpr pulse::l10n::StringId kDiagnosticsActions[] = {
            pulse::l10n::StringId::OpenDiagnostics,
            pulse::l10n::StringId::ClearDiagnostics,
            pulse::l10n::StringId::ExportDiagnostics,
        };
        for (int i = 0; i < 3; ++i) {
            fluent::ControlState state{};
            state.enabled = !vm.settings_diagnostics_exporting;
            state.hovered = state.enabled &&
                IsHovered(vm, HitTestResult::SettingsDiagnosticsAction, i);
            DrawSettingsButton(vm, {lay.diagnostics_action[i],
                pulse::l10n::Get(kDiagnosticsActions[i]), {},
                fluent::ButtonKind::Standard, state});
        }

        if (!vm.settings_index_error.empty()) {
            MakeBrush(dc, theme.danger, brDanger_);
            DrawTextRect(dc, compositor_->SmallFormat(), brDanger_.get(),
                         vm.settings_index_error,
                         lay.content.left + pad, lay.diagnostics_card.bottom + 8.0f * scale_,
                         lay.content.right - lay.content.left - pad * 2, 36.0f * scale_);
        }

    } else if (vm.settings_page == 4) {
        using I = pulse::l10n::StringId;
        auto draw_card = [&](const D2D1_RECT_F& card) {
            if (card.right <= card.left || card.bottom <= card.top) return;
            MakeBrush(dc, (vm.dark && !IsHighContrast() ? theme.fill_input : WithAlpha(theme.surface_card, std::max(card_alpha_, 0.65f))), brFillInput_);
            FillRoundedRect(dc, brFillInput_.get(), card.left, card.top,
                            card.right - card.left, card.bottom - card.top, 8.0f * scale_);
            MakeBrush(dc, theme.stroke_card, brStrokeCard_);
            dc->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f * scale_, 8.0f * scale_),
                                     brStrokeCard_.get(), 1.0f);
        };
        auto divider = [&](const D2D1_RECT_F& row) {
            if (row.bottom <= row.top) return;
            MakeBrush(dc, theme.stroke_divider, brStrokeDivider_);
            FillRect(dc, brStrokeDivider_.get(), row.left + 16 * scale_, row.bottom,
                row.right - row.left - 32 * scale_, 1);
        };
        auto label = [&](const D2D1_RECT_F& row, const D2D1_RECT_F& bounds,
                         I title, const wchar_t* icon) {
            DrawIconText(row.left + 16 * scale_, (bounds.top + bounds.bottom) * 0.5f - 12 * scale_, 24 * scale_,
                24 * scale_, icon, L"", theme.text_secondary, 0.85f);
            painter_.DrawText(pulse::l10n::Get(title), bounds, compositor_->TextFormat(), theme.text);
        };
        auto caption = [&](std::wstring_view value, const D2D1_RECT_F& bounds) {
            if (bounds.bottom <= bounds.top) return;
            painter_.DrawWrappedCaption(value, D2D1::Point2F(bounds.left, bounds.top),
                bounds.right - bounds.left, theme.text_secondary);
        };
        auto button = [&](const D2D1_RECT_F& bounds, std::wstring_view value,
                          fluent::ButtonKind kind, const fluent::ControlState& state) {
            fluent::ButtonSpec spec{bounds, value, {}, kind, state};
            spec.wrap_text = true;
            DrawSettingsButton(vm, spec);
        };
        for (auto row : {lay.dup_scope_row, lay.dup_target_row, lay.dup_skip_small_row, lay.dup_min_row, lay.dup_actions_row}) {
            if (row.bottom <= row.top) continue;
            row.top += 2*scale_; row.bottom -= 2*scale_;
            draw_card(row);
        }
        label(lay.dup_scope_row, lay.dup_scope_label, I::DupScopeLabel, kIconSearch);
        caption(vm.dup_hint, lay.dup_hint);
        divider(lay.dup_scope_row);
        if (lay.dup_target_row.bottom > lay.dup_target_row.top) {
            label(lay.dup_target_row, lay.dup_target_label, I::DupTargetLabel, L"\xED25");
            divider(lay.dup_target_row);
        }
        label(lay.dup_skip_small_row, lay.dup_skip_small_label, I::DupSkipSmallFiles, L"\xE8A4");
        fluent::ControlState skip_small{};
        skip_small.checked = vm.dup_skip_small_files;
        skip_small.enabled = !vm.dup_scanning;
        skip_small.hovered = skip_small.enabled && IsHovered(vm, HitTestResult::SettingsDupSkipSmallFiles);
        DrawSettingsSwitch(vm, L"duplicate:skip-small", lay.dup_skip_small_switch, skip_small);
        divider(lay.dup_skip_small_row);
        label(lay.dup_min_row, lay.dup_min_label, I::DupMinSize, L"\xE8A4");
        divider(lay.dup_min_row);
        static constexpr pulse::l10n::StringId kScope[] = {
            pulse::l10n::StringId::DupScopeFolder,
            pulse::l10n::StringId::DupScopeDrive,
            pulse::l10n::StringId::DupScopeAll,
        };
        for (int i = 0; i < 3; ++i) {
            fluent::SegmentedItemSpec segment;
            segment.bounds = lay.dup_scope[i];
            if (i == 0 && !lay.dup_scope_stacked)
                painter_.DrawSegmentedTrack(D2D1::RectF(segment.bounds.left,
                    segment.bounds.top, lay.dup_scope[2].right, lay.dup_scope[2].bottom));
            segment.shared_track = !lay.dup_scope_stacked;
            segment.text = pulse::l10n::Get(kScope[i]);
            segment.position = lay.dup_scope_stacked ? fluent::SegmentPosition::Single
                             : i == 0 ? fluent::SegmentPosition::First
                             : i == 2 ? fluent::SegmentPosition::Last
                                      : fluent::SegmentPosition::Middle;
            segment.state.selected = vm.dup_scope == i;
            segment.state.enabled = !vm.dup_scanning;
            segment.state.hovered = segment.state.enabled &&
                IsHovered(vm, HitTestResult::SettingsDupScope, i);
            DrawSettingsSegment(vm, segment);
        }
        if (vm.dup_scope == 0) {
            MakeBrush(dc, theme.text, brText_);
            const std::wstring folder = vm.dup_folder.empty()
                ? pulse::l10n::Get(pulse::l10n::StringId::DupFolderPlaceholder)
                : vm.dup_folder;
            DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), compositor_->SmallFormat(), brText_.get(), folder,
                         lay.dup_target_summary.left, lay.dup_target_summary.top,
                         lay.dup_target_summary.right - lay.dup_target_summary.left,
                         lay.dup_target_summary.bottom - lay.dup_target_summary.top);
            fluent::ControlState browse{};
            browse.enabled = !vm.dup_scanning;
            browse.hovered = browse.enabled && IsHovered(vm, HitTestResult::SettingsDupBrowse);
            button(lay.dup_browse, pulse::l10n::Get(I::DupBrowse),
                fluent::ButtonKind::Standard, browse);
        } else if (vm.dup_scope == 1) {
            for (size_t i = 0; i < vm.dup_drives.size() && i < lay.dup_drives.size(); ++i) {
                fluent::ControlState chip{};
                chip.checked = vm.dup_drives[i].selected;
                chip.selected = vm.dup_drives[i].selected;
                chip.enabled = !vm.dup_scanning;
                chip.hovered = chip.enabled &&
                    IsHovered(vm, HitTestResult::SettingsDupDrive, static_cast<int>(i));
                button(lay.dup_drives[i], vm.dup_drives[i].label,
                    fluent::ButtonKind::Toggle, chip);
            }
        }
        static constexpr pulse::l10n::StringId kMin[] = {
            pulse::l10n::StringId::DupMinSize1KB,
            pulse::l10n::StringId::DupMinSize1MB,
            pulse::l10n::StringId::DupMinSize10MB,
        };
        for (int i = 0; i < 3; ++i) {
            fluent::SegmentedItemSpec segment;
            segment.bounds = lay.dup_min_size[i];
            if (i == 0) painter_.DrawSegmentedTrack(D2D1::RectF(segment.bounds.left,
                segment.bounds.top, lay.dup_min_size[2].right, lay.dup_min_size[2].bottom));
            segment.shared_track = true;
            segment.text = pulse::l10n::Get(kMin[i]);
            segment.position = i == 0 ? fluent::SegmentPosition::First
                             : i == 2 ? fluent::SegmentPosition::Last
                                      : fluent::SegmentPosition::Middle;
            segment.state.selected = vm.dup_min_size == i;
            segment.state.enabled = !vm.dup_scanning && vm.dup_skip_small_files;
            segment.state.hovered = segment.state.enabled &&
                IsHovered(vm, HitTestResult::SettingsDupMinSize, i);
            DrawSettingsSegment(vm, segment);
        }
        fluent::ControlState scan{};
        scan.enabled = vm.dup_can_scan && !vm.dup_scanning;
        scan.hovered = scan.enabled && IsHovered(vm, HitTestResult::SettingsDupScan);
        button(lay.dup_scan, pulse::l10n::Get(I::DupScan), fluent::ButtonKind::Primary, scan);
        fluent::ControlState cancel{};
        cancel.enabled = vm.dup_scanning;
        cancel.hovered = cancel.enabled && IsHovered(vm, HitTestResult::SettingsDupCancel);
        button(lay.dup_cancel, pulse::l10n::Get(I::Cancel), fluent::ButtonKind::Standard, cancel);
        if (vm.dup_show_progress) {
            draw_card(lay.dup_progress);
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->SmallFormat(), brText_.get(), vm.dup_status,
                         lay.dup_progress.left + 16.0f * scale_, lay.dup_progress.top + 10.0f * scale_,
                         lay.dup_progress.right - lay.dup_progress.left - 32.0f * scale_,
                         18.0f * scale_);
            MakeBrush(dc, theme.text_secondary, brTextSecondary_);
            DrawTextRect(dc, compositor_->SmallFormat(), brTextSecondary_.get(), vm.dup_speed,
                         lay.dup_progress.left + 16.0f * scale_, lay.dup_progress.top + 28.0f * scale_,
                         lay.dup_progress.right - lay.dup_progress.left - 32.0f * scale_,
                         16.0f * scale_);
            fluent::ProgressSpec bar;
            bar.bounds = D2D1::RectF(lay.dup_progress.left + 16.0f * scale_,
                                     lay.dup_progress.bottom - 18.0f * scale_,
                                     lay.dup_progress.right - 16.0f * scale_,
                                     lay.dup_progress.bottom - 10.0f * scale_);
            bar.indeterminate = vm.dup_progress_indeterminate;
            bar.value = vm.dup_progress_value;
            bar.animation_progress = vm.dup_animation;
            painter_.DrawProgressBar(bar);
        }
        caption(vm.dup_empty, lay.dup_empty);
        const auto groups = vm.DuplicateGroups();
        size_t visible_file = 0;
        for (size_t i = 0; i < lay.dup_group_cards.size(); ++i) {
            const size_t g = lay.dup_first_group + i;
            const auto& card = lay.dup_group_cards[i];
            if (!VisibleInContent(card, lay.content)) continue;
            draw_card(card);
            MakeBrush(dc, theme.text, brText_);
            DrawTextRect(dc, compositor_->TextFormat(), brText_.get(), groups[g].title,
                         card.left + 16.0f * scale_, card.top + 12.0f * scale_,
                         card.right - card.left - 32.0f * scale_, 24.0f * scale_);
            while (visible_file < lay.dup_keep.size() &&
                   lay.dup_keep_group[visible_file] < static_cast<int>(g)) ++visible_file;
            while (visible_file < lay.dup_keep.size() &&
                   lay.dup_keep_group[visible_file] == static_cast<int>(g)) {
                const size_t item = visible_file++;
                const int f = lay.dup_keep_file[item];
                const auto& keep_rc = lay.dup_keep[item];
                const auto& open_rc = lay.dup_open[item];
                if (!VisibleInContent(open_rc, lay.content) &&
                    !VisibleInContent(keep_rc, lay.content)) continue;
                const auto& file = groups[g].files[f];
                fluent::ControlState radio{};
                radio.checked = file.keep;
                radio.enabled = !vm.dup_scanning;
                radio.hovered = radio.enabled &&
                    IsHovered(vm, HitTestResult::SettingsDupKeep, static_cast<int>(g),
                              static_cast<int>(f));
                painter_.DrawRadioButton(keep_rc,
                    pulse::l10n::Get(pulse::l10n::StringId::DupKeep), radio);
                MakeBrush(dc, theme.text, brText_);
                DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), compositor_->SmallFormat(),
                    brText_.get(), file.name, open_rc.left, open_rc.top,
                    open_rc.right - open_rc.left, 18 * scale_);
                const bool open_hovered = IsHovered(vm, HitTestResult::SettingsDupOpen,
                    static_cast<int>(g), f);
                MakeBrush(dc, open_hovered ? theme.accent_ink : theme.text_secondary, brTextSecondary_);
                DrawTextEndEllipsis(compositor_, theme.bg, dc, compositor_->DwriteFactory(), compositor_->SmallFormat(),
                    brTextSecondary_.get(), file.detail, open_rc.left, open_rc.top + 18 * scale_,
                    open_rc.right - open_rc.left, 18 * scale_);
            }
            if (VisibleInContent(lay.dup_group_ignore[i], lay.content)) {
                fluent::ControlState ignore{};
                ignore.enabled = !vm.dup_scanning;
                ignore.hovered = ignore.enabled &&
                    IsHovered(vm, HitTestResult::SettingsDupGroupIgnore, static_cast<int>(g));
                button(lay.dup_group_ignore[i], pulse::l10n::Get(I::DupIgnoreGroup),
                    fluent::ButtonKind::Standard, ignore);
            }
            if (VisibleInContent(lay.dup_group_delete[i], lay.content)) {
                fluent::ControlState del{};
                del.enabled = vm.dup_can_recycle;
                del.hovered = del.enabled &&
                    IsHovered(vm, HitTestResult::SettingsDupGroupDelete, static_cast<int>(g));
                button(lay.dup_group_delete[i], RecycleDuplicateGroupLabel(),
                    fluent::ButtonKind::Danger, del);
            }
        }
        if (vm.dup_show_delete_all) {
            fluent::ControlState all{};
            all.enabled = vm.dup_can_recycle;
            all.hovered = all.enabled && IsHovered(vm, HitTestResult::SettingsDupDeleteAll);
            button(lay.dup_delete_all, vm.dup_delete_all, fluent::ButtonKind::Danger, all);
        }
    }
    dc->PopAxisAlignedClip();

    const auto bar = SettingsScrollbar(lay, vm.settings_scroll, scale_);
    if (bar.content_extent > bar.viewport_extent + 1.0f) painter_.DrawScrollbar(bar);
    });
    surface_animating_ |= settings_content_surface_.pending;
    if (vm.settings_focus_region != HitTestResult::None) {
        for (const auto& target : SettingsControls(vm, rect, false)) {
            if (target.region != vm.settings_focus_region || target.index != vm.settings_focus_index ||
                target.sub_index != vm.settings_focus_sub_index || target.path != vm.settings_focus_key) continue;
            const bool navigation = target.region == HitTestResult::SettingsNav;
            dc->PushAxisAlignedClip(navigation ? lay.nav : lay.content, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            auto bounds = target.control_bounds;
            const float inset = 3 * scale_;
            bounds.left += inset; bounds.top += inset;
            bounds.right -= inset; bounds.bottom -= inset;
            painter_.DrawFocusRing(bounds, (std::max)(0.0f, theme.radius_control * scale_ - inset));
            dc->PopAxisAlignedClip();
            break;
        }
    }
}

D2D1_RECT_F MainRenderer::SettingsDropdownBounds(const WindowViewModel& vm, int index, float window_w, float window_h) const {
    const auto l=MakeSettingsLayout(vm,D2D1::RectF(0,0,window_w,window_h),scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(window_w),false,MaintenanceProgress(vm));
    if (index == kSettingsEncodingDropdown) return l.content_encoding_choice;
    if (index == 3) return l.terminal_shell_choice;
    if (index == 4) return l.terminal_font_choice;
    if (index == 5) return l.terminal_size_choice;
    return index==0 ? l.effect_choice : index==2 ? l.external_open_choice : l.language_choice;
}

float MainRenderer::SettingsDestinationOffset(const WindowViewModel& vm, int setting_id, float window_w, float window_h) const {
    const auto l=MakeSettingsLayout(vm,D2D1::RectF(0,0,window_w,window_h),scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(window_w));
    using I=l10n::StringId;
    D2D1_RECT_F target{};
    switch(static_cast<I>(setting_id)) {
    case I::SettingsFileCheck: target=l.checks[0].title;break;
    case I::SettingsCreateLink: target=l.link_cards[LinkManualCard].bounds;break;
    case I::SettingsLinkMigration: target=l.link_cards[LinkMigrationCard].bounds;break;
    case I::SettingsTextRender: target=l.text_render_card;break;
    case I::TerminalPanel:
    case I::SettingsTerminalShell: target=l.terminal_shell_card;break;
    case I::TerminalFont: target=l.terminal_font_card;break;
    case I::TerminalFontSize: target=l.terminal_size_card;break;
    case I::TerminalFollowDirectory: target=l.terminal_follow_row;break;
    case I::SettingsExplorerTakeover: target=l.explorer_takeover_row;break;
    case I::SettingsFileDialogBridge: target=l.file_dialog_bridge_row;break;
    case I::SettingsFileDialogTakeover: target=l.file_dialog_takeover_row;break;
    case I::SettingsLockWindowSize: target=l.window_size_lock_row;break;
    case I::SettingsChangeDays: target=l.change_days_row;break;
    case I::SettingsTheme: target=l.theme_row;break;
    case I::SettingsThemeColor: target=l.accent_card;break;
    case I::SettingsWindowEffect: target=l.effect_card;break;
    case I::SettingsLanguage: target=l.language_card;break;
    case I::SettingsLaunch: target=l.startup_row[0];break;
    case I::SettingsKeepRunning: target=l.startup_row[1];break;
    case I::SettingsDefaultManager: target=l.startup_row[2];break;
    case I::CloseLastTabWindow: target=l.last_tab_row;break;
    case I::SettingsRowHeight: target=l.density_card;break;
    case I::SettingsShowPerformance: target=l.performance_row;break;
    case I::SettingsTextCompare: target=l.text_compare_row;break;
    case I::ListSmartDate: target=l.list_style_row[0];break;
    case I::ListZebraRows: target=l.list_style_row[1];break;
    case I::ListSizeBar: target=l.list_style_row[2];break;
    case I::SettingsFolderSort: target=l.folder_sort_card;break;
    case I::ImageFolderView: target=l.image_view_card;break;
    case I::AutoFolderSize: target=l.auto_folder_size_row;break;
    case I::SettingsWallpaper: target=l.wallpaper_card;break;
    case I::SettingsMatchBackground: target=l.wallpaper_fit_card;break;
    case I::SettingsWallpaperLook: target=l.wallpaper_look_card;break;
    case I::SettingsWallpaperBlur: target=l.wallpaper_blur_card;break;
    case I::SettingsStagingTray: target=l.staging_tray_row;break;
    case I::SettingsShowHidden: target=l.hidden_files_row;break;
    case I::SettingsShowProtected: target=l.protected_files_row;break;
    case I::PinnedNames: target=l.pinned_names_row;break;
    case I::VerticalTabs: target=l.vertical_tabs_row;break;
    case I::SettingsBlankClickBack: target=l.blank_click_row;break;
    case I::SettingsNewTabHome: target=l.new_tab_row;break;
    case I::SettingsExternalOpen: target=l.external_open_card;break;
    case I::SettingsChangeTracking: target=l.change_tracking_row;break;
    case I::GlobalSearch: target=l.global_search_row;break;
    case I::GlobalSearchHotkey: target=l.global_search_hotkey_row;break;
    case I::SearchPinyin: target=l.search_pinyin_row;break;
    case I::ContentIndexManage: target=l.section[1];break;
    case I::ConfigurationLocation: target=l.configuration_path;break;
    case I::SettingsTransfer:
    case I::ExportSettingsTitle:
    case I::ImportSettingsTitle:
        target=l.transfer_card;break;
    case I::IndexLocation: target=l.index_path;break;
    case I::LocalDrives: if(!l.index_volume_rows.empty()) target=l.index_volume_rows.front();break;
    case I::Exclusions: target=l.index_exclude_action;break;
    case I::ServerFolders: target=l.network_action[0];break;
    default: return 0;
    }
    return (std::max)(0.0f,target.top-l.content_origin-20*scale_);
}

float MainRenderer::SettingsMaxScroll(const WindowViewModel& vm, float window_w, float window_h) const {
    const D2D1_RECT_F rect = D2D1::RectF(0, 0, window_w, window_h);
    const SettingsLayout lay = MakeSettingsLayout(vm, rect, scale_, title_bar_height_,
                                                  status_height_, &painter_, EffectiveSidebarWidth(rect.right), false, MaintenanceProgress(vm));
    const float view = (std::max)(0.0f, lay.content.bottom - lay.content.top);
    return (std::max)(0.0f, lay.content_h - view);
}

bool MainRenderer::SettingsScrollbarGeometry(const WindowViewModel& vm, float window_w,
                                            float window_h, D2D1_RECT_F& track,
                                            D2D1_RECT_F& thumb, float& maximum) const {
    const auto lay = MakeSettingsLayout(vm, D2D1::RectF(0, 0, window_w, window_h), scale_,
                                       title_bar_height_, status_height_, &painter_, EffectiveSidebarWidth(window_w), false, MaintenanceProgress(vm));
    const auto bar = SettingsScrollbar(lay, vm.settings_scroll, scale_);
    track = bar.viewport;
    thumb = fluent::ScrollbarThumbRect(bar, scale_);
    maximum = (std::max)(0.0f, bar.content_extent - bar.viewport_extent);
    return maximum > 1.0f;
}

} // namespace pulse::ui
