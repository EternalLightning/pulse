// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "search_banner_layout.h"
#include "listing_recovery.h"
#include "banner_reveal.h"
#include "toolbar_layout.h"
#include "toolbar_command_state.h"
// ui_hit_test.cpp — Hit testing and tab-strip queries.
#include "ui_renderer.h"
#include "home_layout.h"
#include "address_search_layout.h"
#include "ui_renderer_internal.h"
#include "breadcrumb_layout.h"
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

bool MainRenderer::TabItemRect(const WindowViewModel& vm, float window_w, int index,
                               D2D1_RECT_F* out) const {
    if (!out || index < 0 || index >= static_cast<int>(vm.tabs.size())) return false;
    if (vm.tabs[static_cast<size_t>(index)].hidden) return false; // collapsed group
    const TabStripMetrics m = ComputeTabStrip(vm, window_w);
    const auto& item = m.items[static_cast<size_t>(index)];
    *out = m.SpanRect(item.left, item.right);
    return true;
}

bool MainRenderer::TabGroupChipRect(const WindowViewModel& vm, float window_w,
                                    int group_index, D2D1_RECT_F* out) const {
    if (!out) return false;
    const TabStripMetrics m = ComputeTabStrip(vm, window_w);
    for (const auto& chip : m.chips) {
        if (chip.group != group_index) continue;
        *out = m.ChipRect(chip.left, chip.width, 4.0f * scale_);
        return true;
    }
    return false;
}

const TabCloseAnimation::Item* MainRenderer::TabStripMetrics::Tab(int index) const {
    if (index < 0 || index >= static_cast<int>(slots.size()) || slots[index].hidden) return nullptr;
    return &items[index];
}

const TabCloseAnimation::Item* MainRenderer::TabStripMetrics::ChipById(int group_id) const {
    for (size_t i = slots.size(); i < slots.size() + chips.size(); ++i)
        if (items[i].group == group_id) return &items[i];
    return nullptr;
}

bool MainRenderer::TagItemRect(const WindowViewModel& vm, float w, float h, int group,
                               int item, D2D1_RECT_F* out) const {
    if (!out) return false;
    std::vector<SidebarSlot> slots;
    LayoutSidebar(vm, SidebarRect(w, h), scale_, slots);
    for (const auto& slot : slots) {
        if (slot.kind == SidebarSlot::Tag && slot.group == group && slot.item == item) {
            *out = slot.rc;
            return true;
        }
    }
    return false;
}

bool MainRenderer::SidebarRowRect(const WindowViewModel& vm, float w, float h, int section_id,
                                  int item, D2D1_RECT_F* out) const {
    if (!out || section_id < 0 || item < 0) return false;
    std::vector<SidebarSlot> slots;
    LayoutSidebar(vm, SidebarRect(w, h), scale_, slots);
    for (const auto& slot : slots) {
        if (slot.kind != SidebarSlot::Item && slot.kind != SidebarSlot::Drive &&
            slot.kind != SidebarSlot::Tag) continue;
        if (slot.group < 0 || slot.group >= static_cast<int>(vm.sidebar.size())) continue;
        if (vm.sidebar[slot.group].id != section_id || slot.item != item) continue;
        *out = slot.rc;
        return true;
    }
    return false;
}

void MainRenderer::HitTestColumnHeader(const PaneViewModel& pane, const D2D1_RECT_F& bounds,
                                       float x, HitTestResult& out) const {
    out.index = -1;
    out.column.reset();
    if (pane.curated_order) {
        out.region = HitTestResult::Pane;
        return;
    }
    const DetailsColumnLayout columns = DetailsColumns(bounds, pane);
    for (int divider = 0; divider < columns.count - 1; ++divider) {
        if (std::abs(x - columns.DividerX(divider)) <= 4.0f * scale_) {
            out.region = HitTestResult::ColumnDivider;
            out.index = divider;
            return;
        }
    }
    out.region = HitTestResult::ColumnHeader;
    int col = 0;
    while (col < columns.count - 1 && x >= columns.DividerX(col)) ++col;
    switch (columns.kinds[static_cast<size_t>(col)]) {
    case ColumnKind::Name: out.column = SortColumn::Name; break;
    case ColumnKind::Path:
        if (pane.content_results || pane.flat_view) out.column = SortColumn::Path;
        else out.region = HitTestResult::Pane;
        break;
    case ColumnKind::Date: out.column = SortColumn::Mtime; break;
    case ColumnKind::Type: out.column = SortColumn::Type; break;
    case ColumnKind::Size: out.column = SortColumn::Size; break;
    case ColumnKind::Cloud:
    case ColumnKind::Dimensions:
    case ColumnKind::Bitrate:
    case ColumnKind::SampleRate:
    case ColumnKind::Duration:
    case ColumnKind::DateTaken: break;
    }
}

HitTestResult MainRenderer::HitTest(const WindowViewModel& vm, const D2D1_RECT_F& rect, float x, float y) const {
    HitTestResult r;
    if (x < rect.left || x >= rect.right || y < rect.top || y >= rect.bottom) return r;

    // Caption buttons own their fixed right-aligned area, including during a
    // tab or group drag. Check it before any other title-bar content.
    if (y < title_bar_height_) {
        const float ctrl_w = kCaptionButtonWidthDip * scale_;
        if (x >= rect.right - ctrl_w) { r.region = HitTestResult::Close; return r; }
        if (x >= rect.right - ctrl_w * 2.0f) { r.region = HitTestResult::Maximize; return r; }
        if (x >= rect.right - ctrl_w * 3.0f) { r.region = HitTestResult::Minimize; return r; }
    }
    if (vm.change_popover.visible) {
        const auto popup = ChangePopoverRect(vm.change_popover, rect, scale_);
        if (ContainsPt(popup, x, y)) {
            r.region = HitTestResult::ChangeOpen;
            r.index = vm.change_popover.row_index;
            r.pane_index = vm.change_popover.pane_index;
            return r;
        }
    }
    if (ContainsTabStripPoint(rect.right, x, y)) {
        const TabStripMetrics strip = ComputeTabStrip(vm, rect.right);
        if (ContainsPt(strip.new_button, x, y)) { r.region = HitTestResult::TabNew; return r; }
        if (ContainsPt(strip.scroll_left, x, y)) {
            if (strip.scroll_offset > 0.0f) r.region = HitTestResult::TabScrollLeft;
            return r;
        }
        if (ContainsPt(strip.scroll_right, x, y)) {
            if (strip.scroll_offset < strip.scroll_max) r.region = HitTestResult::TabScrollRight;
            return r;
        }
        if (!ContainsPt(strip.viewport, x, y) || (!strip.vertical && y < strip.y)) return r;
        const bool rail = strip.vertical && SidebarRailLayout(VerticalTabsWidth(rect.right), scale_);
        auto hitTab = [&](int i) -> bool {
            if (vm.tabs[static_cast<size_t>(i)].hidden) return false;
            const auto& item = strip.items[static_cast<size_t>(i)];
            float tabLeft = item.left + vm.tabs[static_cast<size_t>(i)].x_offset * strip.pitch;
            if (vm.tab_drag_index >= 0 && i >= vm.tab_drag_index &&
                i < vm.tab_drag_index + std::max(1, vm.tab_drag_count)) {
                // Floating run: positions follow the drag cursor, skipping
                // hidden (collapsed) members just like the draw path.
                float fx = vm.tab_drag_x;
                for (int k = vm.tab_drag_index; k < i; ++k)
                    if (!vm.tabs[static_cast<size_t>(k)].hidden) fx += strip.pitch;
                tabLeft = fx;
            }
            const auto bounds = strip.SpanRect(tabLeft, tabLeft + (item.right - item.left));
            if (x < bounds.left || x >= bounds.right ||
                (strip.vertical && (y < bounds.top || y >= bounds.bottom))) return false;
            r.index = i;
            const bool show_close = !rail && TabCloseVisible(vm, i, bounds.right - bounds.left, scale_);
            const float close_hit = (kTabClosePadDip + kTabCloseSizeDip) * scale_;
            r.region = show_close && x >= bounds.right - close_hit
                ? HitTestResult::TabClose : HitTestResult::Tab;
            return true;
        };
        // Raised run is on top, so it wins overlapping hits.
        if (vm.tab_drag_index >= 0 && vm.tab_drag_index < static_cast<int>(vm.tabs.size())) {
            const int dragN = std::max(1, vm.tab_drag_count);
            for (int k = vm.tab_drag_index;
                 k < vm.tab_drag_index + dragN && k < static_cast<int>(vm.tabs.size()); ++k)
                if (hitTab(k)) return r;
        }
        // The active tab is drawn over siblings and chips during animation.
        for (int i = 0; i < static_cast<int>(vm.tabs.size()); ++i)
            if (vm.tabs[static_cast<size_t>(i)].active && hitTab(i)) return r;
        // Group chips use the same animated/floating positions as drawing.
        for (const auto& chip : strip.chips) {
            float chip_left = chip.left;
            if (chip.group >= 0 && chip.group < static_cast<int>(vm.tab_groups.size())) {
                const auto& group = vm.tab_groups[static_cast<size_t>(chip.group)];
                chip_left += group.x_offset;
                if (vm.tab_drag_chip && vm.tab_drag_index >= 0 &&
                    vm.tab_drag_index < static_cast<int>(vm.tabs.size()) &&
                    vm.tabs[static_cast<size_t>(vm.tab_drag_index)].group == chip.group) {
                    chip_left = group.collapsed ? vm.tab_drag_x
                        : vm.tab_drag_x - chip.width - 4.0f * scale_;
                }
            }
            if (ContainsPt(strip.ChipRect(chip_left, chip.width, 4.0f * scale_), x, y)) {
                r.region = HitTestResult::TabGroup;
                r.index = chip.group;
                return r;
            }
        }
        for (int i = 0; i < static_cast<int>(vm.tabs.size()); ++i) {
            if (vm.tab_drag_index >= 0 && i >= vm.tab_drag_index &&
                i < vm.tab_drag_index + std::max(1, vm.tab_drag_count)) continue;
            if (hitTab(i)) return r;
        }
        return r;
    }

    if (vm.settings_open && x >= EffectiveSidebarWidth(rect.right) &&
        y >= ToolbarTop() + 44*scale_ && y < rect.bottom - status_height_) {
        D2D1_RECT_F track{}, thumb{};
        float maximum = 0.0f;
        if (SettingsScrollbarGeometry(vm, rect.right, rect.bottom, track, thumb, maximum) &&
            ContainsPt(track, x, y)) {
            r.region = HitTestResult::Scrollbar;
            return r;
        }
        const SettingsLayout lay = MakeSettingsLayout(vm, rect, scale_, title_bar_height_,
                                                      status_height_, &painter_, EffectiveSidebarWidth(rect.right));
        if (y >= rect.bottom - status_height_) {
            r.region = StatusBarHitRegion(vm, rect, x, y, scale_, status_height_,
                                          compositor_);
            return r;
        }
        for (int i = 0; i < kSettingsNavCount; ++i) {
            if (ContainsPt(lay.nav_row[i], x, y)) {
                r.region = HitTestResult::SettingsNav;
                r.index = i;
                return r;
            }
        }
        if (ContainsPt(lay.content, x, y)) {
            if (vm.settings_page == 10 || vm.settings_page == 11 || vm.settings_page == 12 || vm.settings_page == 13) {
                for (const auto& control : SettingsControls(vm, rect))
                    if (control.region != HitTestResult::SettingsNav && ContainsPt(control.control_bounds, x, y)) return control;
                return r;
            }
            for(int i=0;i<2;++i) if(ContainsPt(lay.disclosure[i],x,y)) {
                r.region=HitTestResult::SettingsDisclosure;r.index=i;return r;
            }
            for(int i=0;i<3;++i) if(ContainsPt(lay.theme_tile[i],x,y)) {
                const int values[]={1,2,0};r.region=HitTestResult::SettingsTheme;r.index=values[i];return r;
            }
            if(ContainsPt(lay.effect_choice,x,y) || ContainsPt(lay.language_choice,x,y)) {
                r.region=HitTestResult::SettingsDropdown;r.index=ContainsPt(lay.effect_choice,x,y) ? 0 : 1;return r;
            }
            if(ContainsPt(lay.new_tab_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=20;return r;}
            if(ContainsPt(lay.external_open_choice,x,y)) {r.region=HitTestResult::SettingsDropdown;r.index=2;return r;}
            const D2D1_RECT_F terminal_choices[] = {
                lay.terminal_shell_choice, lay.terminal_font_choice, lay.terminal_size_choice};
            for (int i = 0; i < 3; ++i) {
                if (ContainsPt(terminal_choices[i], x, y)) {
                    r.region = HitTestResult::SettingsDropdown;
                    r.index = 3 + i;
                    return r;
                }
            }
            if(ContainsPt(lay.terminal_follow_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=39;return r;}
            if(ContainsPt(lay.performance_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=4;return r;}
            if(ContainsPt(lay.auto_folder_size_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=35;return r;}
            if(ContainsPt(lay.staging_tray_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=36;return r;}
            if(ContainsPt(lay.text_compare_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=33;return r;}
            for(int list_row=0;list_row<3;++list_row)
                if(ContainsPt(lay.list_style_row[list_row],x,y)) {r.region=HitTestResult::SettingsToggle;r.index=17+list_row;return r;}
            const D2D1_RECT_F actions[]={lay.content_pause,lay.content_options,lay.content_rebuild};
            for(int i=0;i<3;++i) if(ContainsPt(actions[i],x,y)) {r.region=HitTestResult::SettingsContentAction;r.index=i+1;return r;}

            if (IsSettingsCategory(vm.settings_page)) {
                if(ContainsPt(lay.explorer_takeover_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=24;return r;}
                if(!vm.settings_system_pending && ContainsPt(lay.file_dialog_bridge_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=38;return r;}
                if(ContainsPt(lay.file_dialog_takeover_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=37;return r;}
                if(ContainsPt(lay.last_tab_row,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=32;return r;}
                if(!vm.settings_system_pending) {
                    if(ContainsPt(lay.startup_row[2],x,y)) {r.region=HitTestResult::SettingsToggle;r.index=21;return r;}
                }
                if (ContainsPt(lay.accent_picker,x,y) || ContainsPt(lay.accent_system,x,y)) {
                    r.region = HitTestResult::SettingsAccent;
                    r.index = ContainsPt(lay.accent_picker,x,y) ? 0 : 1;
                    return r;
                }
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.density_row[i], x, y)) {
                        r.region = HitTestResult::SettingsDensity;
                        r.index = i;
                        return r;
                    }
                    if (ContainsPt(lay.text_render_row[i], x, y)) {
                        r.region = HitTestResult::SettingsTextRender;
                        r.index = i;
                        return r;
                    }
                }
                for (int i = 0; i < 4; ++i) {
                    if (ContainsPt(lay.image_view_row[i], x, y)) {
                        r.region = HitTestResult::SettingsImageFolderView;
                        r.index = i;
                        return r;
                    }
                }
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.folder_sort_row[i], x, y)) {
                        r.region = HitTestResult::SettingsFolderSort;
                        r.index = i;
                        return r;
                    }
                }
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.language_segment[i], x, y)) {
                        r.region = HitTestResult::SettingsLanguage;
                        r.index = i;
                        return r;
                    }
                }
                for (int i = 0; i < kWindowEffectCount; ++i) {
                    if (ContainsPt(lay.effect_row[i], x, y)) {
                        r.region = HitTestResult::SettingsEffect;
                        r.index = i;
                        return r;
                    }
                }
                if (ContainsPt(lay.wallpaper_choose, x, y)) {
                    r.region = HitTestResult::SettingsWallpaper;
                    r.index = 0;
                    return r;
                }
                if (ContainsPt(lay.wallpaper_clear, x, y)) {
                    r.region = HitTestResult::SettingsWallpaper;
                    r.index = 1;
                    return r;
                }
                if (ContainsPt(lay.wallpaper_fit, x, y)) {
                    const auto size = material_.LoadedSourceSize(vm.background_image);
                    if (!vm.settings_lock_window_size && size.cx > 0 && size.cy > 0) {
                        r.region = HitTestResult::SettingsWallpaper;
                        r.index = 2;
                    }
                    return r;
                }
                if (ContainsPt(lay.wallpaper_look_value,x,y)) {
                    r.region = HitTestResult::SettingsWallpaperLook;
                    r.index = 0;
                    return r;
                }
                if (ContainsPt(lay.window_size_lock_row,x,y)) {
                    r.region = HitTestResult::SettingsToggle; r.index = 34; return r;
                }
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.wallpaper_blur_row[i], x, y)) {
                        r.region = HitTestResult::SettingsWallpaperBlur;
                        r.index = i;
                        return r;
                    }
                }
                if (ContainsPt(lay.hidden_files_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle;
                    r.index = 5;
                    return r;
                }
                if (ContainsPt(lay.protected_files_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle; r.index = 16; return r;
                }
                if (ContainsPt(lay.vertical_tabs_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle;
                    r.index = 49;
                    return r;
                }
                if (ContainsPt(lay.pinned_names_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle;
                    r.index = 6;
                    return r;
                }
                if (ContainsPt(lay.blank_click_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle;
                    r.index = 7;
                    return r;
                }
                if (ContainsPt(lay.change_tracking_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle; r.index = 8; return r;
                }
                for (int i = 0; i < 3; ++i) if (ContainsPt(lay.change_days[i], x, y)) {
                    r.region = HitTestResult::SettingsChangeDays; r.index = i; return r;
                }
                for (int i = 0; i < 2; ++i) {
                    if (ContainsPt(lay.startup_row[i], x, y)) {
                        r.region = HitTestResult::SettingsToggle;
                        r.index = i + 1;
                        return r;
                    }
                }
                for (int i = 0; i < 2 + static_cast<int>(vm.settings_transfer_pending); ++i) {
                    if (!vm.settings_transfer_busy && ContainsPt(lay.transfer_action[i], x, y)) {
                        r.region = HitTestResult::SettingsDiagnosticsAction;
                        r.index = i + 3;
                        return r;
                    }
                }
                for (int i = 0; i < 2; ++i) if (ContainsPt(lay.configuration_action[i], x, y)) {
                    r.region = HitTestResult::SettingsConfigurationAction; r.index = i; return r;
                }
            } else if (vm.settings_page == 1) {
                if (ContainsPt(lay.global_search_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle; r.index = 15; return r;
                }
                if (ContainsPt(lay.search_pinyin_row, x, y)) {
                    r.region = HitTestResult::SettingsToggle; r.index = 9; return r;
                }
                if (ContainsPt(lay.content_index_row, x, y)) {
                    r.region = HitTestResult::SettingsContentIndex; return r;
                }
                for (int i = 0; i < 4; ++i) {
                    if (ContainsPt(lay.index_action[i], x, y)) {
                        r.region = HitTestResult::SettingsIndexAction;
                        r.index = i;
                        return r;
                    }
                }
                for (size_t i = 0; i < lay.index_volume_rows.size(); ++i) {
                    if (ContainsPt(lay.index_volume_rows[i], x, y)) {
                        r.region = HitTestResult::SettingsIndexVolume;
                        r.index = static_cast<int>(i);
                        return r;
                    }
                }
                if (ContainsPt(lay.index_exclude_action, x, y)) {
                    r.region = HitTestResult::SettingsIndexExcludeAction;
                    r.index = 0;
                    return r;
                }
                for (size_t i = 0; i < lay.index_exclude_remove.size(); ++i) {
                    if (ContainsPt(lay.index_exclude_remove[i], x, y)) {
                        r.region = HitTestResult::SettingsIndexExcludeRemove;
                        r.index = static_cast<int>(i);
                        return r;
                    }
                }
                for (int i = 0; i < 2; ++i) {
                    if (ContainsPt(lay.network_action[i], x, y)) {
                        r.region = HitTestResult::SettingsNetworkAction;
                        r.index = i;
                        return r;
                    }
                }
                for (size_t i = 0; i < lay.network_remove.size(); ++i) {
                    if (ContainsPt(lay.network_remove[i], x, y)) {
                        r.region = HitTestResult::SettingsNetworkRemove;
                        r.index = static_cast<int>(i);
                        return r;
                    }
                }
            } else if (vm.settings_page == 2) {
                if(ContainsPt(lay.ctx_layer[1],x,y)) {r.region=HitTestResult::SettingsCtxPivot;r.index=5;return r;}
                for(int i=0;i<3;++i) {
                    if(ContainsPt(lay.pulse_preset[i],x,y)) {r.region=HitTestResult::SettingsToggle;r.index=60+i;return r;}
                    if(ContainsPt(lay.pulse_tab[i],x,y)) {r.region=HitTestResult::SettingsToggle;r.index=64+i;return r;}
                }
                if(ContainsPt(lay.pulse_restore,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=67;return r;}
                if(ContainsPt(lay.pulse_order_reset,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=ui::kSettingsMenuOrderReset;return r;}
                if(ContainsPt(lay.pulse_preview,x,y)) {
                    auto still=vm;still.settings_menu_drag=-1;
                    for(const auto& row:LayoutPulsePreview(still,PulsePreviewBox(lay.pulse_preview,scale_),scale_).rows)
                        if(ContainsPt(row.rect,x,y)) {r.region=HitTestResult::SettingsToggle;r.index=PulseMenuRowHit(row.row);return r;}
                }
                for(size_t i=0;i<lay.context_rows.size();++i) if(ContainsPt(lay.context_rows[i],x,y)) {
                    r.region=HitTestResult::SettingsToggle;r.index=100+static_cast<int>(i);return r;
                }
            } else if (vm.settings_page == 5) {
                const int action=HitTestSettingsSysCtx(lay,vm,x,y);
                if(action>=0) {r.region=HitTestResult::SettingsSysCtx;r.index=action;return r;}
            } else if (vm.settings_page == 3) {
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.about_action[i], x, y)) {
                        r.region = HitTestResult::SettingsAboutAction;
                        r.index = i;
                        return r;
                    }
                }
                if (ContainsPt(lay.diagnostics_perf, x, y)) {
                    r.region = HitTestResult::SettingsToggle;
                    r.index = 4;
                    return r;
                }
                for (int i = 0; i < 3; ++i) {
                    if (!vm.settings_diagnostics_exporting &&
                        ContainsPt(lay.diagnostics_action[i], x, y)) {
                        r.region = HitTestResult::SettingsDiagnosticsAction;
                        r.index = i;
                        return r;
                    }
                }
            } else if (vm.settings_page == 4) {
                for (int i = 0; i < 3; ++i) {
                    if (ContainsPt(lay.dup_scope[i], x, y)) {
                        r.region = HitTestResult::SettingsDupScope;
                        r.index = i;
                        return r;
                    }
                }
                if (ContainsPt(lay.dup_browse, x, y)) {
                    r.region = HitTestResult::SettingsDupBrowse;
                    return r;
                }
                for (size_t i = 0; i < lay.dup_drives.size(); ++i) {
                    if (ContainsPt(lay.dup_drives[i], x, y)) {
                        r.region = HitTestResult::SettingsDupDrive;
                        r.index = static_cast<int>(i);
                        return r;
                    }
                }
                if (!vm.dup_scanning && ContainsPt(lay.dup_skip_small_row, x, y)) {
                    r.region = HitTestResult::SettingsDupSkipSmallFiles;
                    return r;
                }
                for (int i = 0; i < 3; ++i) {
                    if (vm.dup_skip_small_files && ContainsPt(lay.dup_min_size[i], x, y)) {
                        r.region = HitTestResult::SettingsDupMinSize;
                        r.index = i;
                        return r;
                    }
                }
                if (ContainsPt(lay.dup_scan, x, y)) {
                    r.region = HitTestResult::SettingsDupScan;
                    return r;
                }
                if (ContainsPt(lay.dup_cancel, x, y)) {
                    r.region = HitTestResult::SettingsDupCancel;
                    return r;
                }
                for (size_t i = 0; i < lay.dup_keep.size(); ++i) {
                    if (ContainsPt(lay.dup_keep[i], x, y)) {
                        r.region = HitTestResult::SettingsDupKeep;
                        r.index = lay.dup_keep_group[i];
                        r.sub_index = lay.dup_keep_file[i];
                        return r;
                    }
                }
                for (size_t i = 0; i < lay.dup_open.size(); ++i) {
                    if (ContainsPt(lay.dup_open[i], x, y)) {
                        r.region = HitTestResult::SettingsDupOpen;
                        r.index = lay.dup_open_group[i];
                        r.sub_index = lay.dup_open_file[i];
                        return r;
                    }
                }
                for (size_t i = 0; i < lay.dup_group_ignore.size(); ++i) {
                    if (ContainsPt(lay.dup_group_ignore[i], x, y)) {
                        r.region = HitTestResult::SettingsDupGroupIgnore;
                        r.index = static_cast<int>(lay.dup_first_group + i);
                        return r;
                    }
                }
                for (size_t i = 0; i < lay.dup_group_delete.size(); ++i) {
                    if (vm.dup_can_recycle && ContainsPt(lay.dup_group_delete[i], x, y)) {
                        r.region = HitTestResult::SettingsDupGroupDelete;
                        r.index = static_cast<int>(lay.dup_first_group + i);
                        return r;
                    }
                }
                if (vm.dup_can_recycle && ContainsPt(lay.dup_delete_all, x, y)) {
                    r.region = HitTestResult::SettingsDupDeleteAll;
                    return r;
                }
            }
        }
        r.region = HitTestResult::Pane;
        return r;
    }

    if (y < ToolbarTop() + 44 * scale_ && (VerticalTabs() || x >= EffectiveSidebarWidth(rect.right))) {
        const auto toolbar = NavigationBar(rect.right);
        const HitTestResult::Region nav[] = {HitTestResult::NavBack, HitTestResult::NavForward,
            HitTestResult::NavUp, HitTestResult::NavRefresh};
        const bool searchOverlay = vm.address_searching && toolbar.compact_search;
        if (!searchOverlay)
            for (int i=0; i<4; ++i) if (RectContains(toolbar.navigation[i],x,y)) {r.region=nav[i]; return r;}
        const auto searchBounds = searchOverlay ? toolbar.expanded_search : toolbar.search;
        if (RectContains(toolbar.operations,x,y)) {r.region=HitTestResult::OperationCenter; return r;}
        if (RectContains(searchBounds,x,y)) {
            r.region = HitTestResult::AddressSearch;
            if (vm.address_searching) {
                const auto layout = LayoutAddressSearch(searchBounds,scale_);
                r.region = HitTestResult::AddressSearchInput;
                if (RectContains(layout.scope,x,y)) r.region=HitTestResult::AddressSearchScope;
                else if (RectContains(layout.name,x,y)) r.region=HitTestResult::AddressSearchMode;
                else if (RectContains(layout.content,x,y)) r.region=HitTestResult::AddressSearchContent;
                else if (RectContains(layout.close,x,y)) r.region=HitTestResult::AddressSearchClose;
                else if (RectContains(layout.options,x,y)) r.region=HitTestResult::AddressSearchOptions;
                else if (vm.address_search_has_text && RectContains(layout.clear,x,y)) r.region=HitTestResult::AddressSearchClear;
            }
            return r;
        }
        if (RectContains(toolbar.address,x,y)) {
            r.region=HitTestResult::AddressBar;
            if (!vm.address_editing) {
                std::vector<BreadcrumbPlaced> placed;
                BreadcrumbLayout(vm.pane,rect.right,placed);
                if (const auto index = HitBreadcrumbSegment(placed, x, y); index >= 0) {
                    const auto& segment = placed[static_cast<size_t>(index)];
                    r.region=HitTestResult::BreadcrumbSegment; r.index=index; r.path=segment.path;
                    if (segment.text != segment.full_text) r.label=segment.full_text;
                }
            }
            return r;
        }
        return r;
    }
    if (x >= EffectiveSidebarWidth(rect.right) && y < title_bar_height_ + ToolbarHeight()) {
        if (vm.settings_open) return r;
        const auto toolbar = MakeToolbarLayout(rect.right, scale_, ToolbarTop(), margin_,
            NewButtonWidthPx(rect.right-EffectiveSidebarWidth(rect.right) < 600 * scale_), EffectiveSidebarWidth(rect.right),
            vm.pane.filter_expand, vm.archive_view || archive_toolbar_motion_.value > 0.0f, EmptyRecycleButtonWidthPx(vm.pane.is_recycle), vm.toolbar_order);
        if (vm.archive_view && vm.pane.selected_count > 0 && RectContains(toolbar.extract,x,y)) {r.region=HitTestResult::Extract; return r;}
        if (vm.archive_view && !vm.pane.loading && RectContains(toolbar.extract_all,x,y)) {r.region=HitTestResult::ExtractAll; return r;}
        if (vm.can_edit_archive && RectContains(toolbar.archive_add,x,y)) {r.region=HitTestResult::ArchiveAdd; return r;}
        if (vm.can_edit_archive && vm.pane.selected_count > 0 && RectContains(toolbar.archive_delete,x,y)) {r.region=HitTestResult::ArchiveDelete; return r;}
        if (vm.pane.is_recycle && RectContains(toolbar.empty_recycle,x,y)) {
            if (vm.can_empty_recycle) r.region=HitTestResult::EmptyRecycle;
            return r;
        }
        if (RectContains(toolbar.sort,x,y)) {r.region=HitTestResult::ToolbarSort; return r;}
        if (RectContains(toolbar.group,x,y)) {
            if (vm.can_group) r.region=HitTestResult::ToolbarGroup;
            return r;
        }
        if (RectContains(toolbar.overflow,x,y)) {
            r.region=HitTestResult::ToolbarMore;
            r.label=l10n::Get(toolbar.has_overflow ? l10n::StringId::More : l10n::StringId::CustomizeCommands);
            return r;
        }
        if (RectContains(toolbar.filter,x,y)) {
            r.region = !vm.pane.filter_text.empty() && vm.pane.filter_expand >= 0.985f &&
                RectContains(FilterClearRect(rect,vm.pane.filter_expand),x,y)
                ? HitTestResult::FilterClear : HitTestResult::FilterBox;
            return r;
        }
        if (RectContains(toolbar.create,x,y)) {
            if (!vm.archive_view && (vm.toolbar_commands.empty() ||
                std::any_of(vm.toolbar_commands.begin(), vm.toolbar_commands.end(), [](const auto& command) {
                    return command.command == 186 && command.enabled;
                }))) r.region=HitTestResult::NewButton;
            return r;
        }
        const HitTestResult::Region commands[]={HitTestResult::Cut,HitTestResult::Copy,HitTestResult::Paste,
            HitTestResult::Rename,HitTestResult::Delete,HitTestResult::Properties,
            HitTestResult::SplitButton,HitTestResult::DetailsToggle,HitTestResult::PaneColumnLayout};
        const ToolbarCommandState command_state{vm.archive_view, vm.pane.selected_count,
            vm.selection_has_drive_root, vm.can_paste};
        for(int i=0;i<9;++i) if(RectContains(toolbar.commands[i],x,y)) {
            if (i < 6 && vm.toolbar_commands_enabled ? (*vm.toolbar_commands_enabled)[i] : command_state.Enabled(i)) r.region=commands[i];
            return r;
        }
        for (const auto& placed : toolbar.placed_commands) if (RectContains(placed.bounds, x, y)) {
            const auto item = std::find_if(vm.toolbar_commands.begin(), vm.toolbar_commands.end(),
                [&](const auto& command) { return command.command == placed.command; });
            if (item != vm.toolbar_commands.end() && item->enabled) {
                r.region = HitTestResult::CustomToolbarCommand;
                r.index = placed.command; r.label = item->text;
            }
            return r;
        }
        return r;
    }
    // Status bar. Only the transfer summary (center-right) is a control;
    // the left folder/selection text must not reopen the copy dialog.
    if (y >= rect.bottom - status_height_) {
        r.region = StatusBarHitRegion(vm, rect, x, y, scale_, status_height_,
                                      compositor_);
        return r;
    }

    if (RectContains(SidebarSettingsRect(rect.right, rect.bottom), x, y)) {
        r.region = HitTestResult::SettingsButton;
        return r;
    }
    // Sidebar.
    D2D1_RECT_F sb = SidebarRect(rect.right, rect.bottom);
    if (RectContains(SidebarHomeRect(rect.right), x, y)) {
        r.region = HitTestResult::HomeButton;
        r.path = L"pulse:home";
        r.label = l10n::Get(l10n::StringId::Home);
        return r;
    }
    if (x >= sb.left && x < sb.right && y >= sb.top && y < sb.bottom) {
        D2D1_RECT_F track{}, thumb{};
        float max_scroll = 0.0f;
        if (SidebarScrollbarGeometry(vm, rect.right, rect.bottom, track, thumb, max_scroll) &&
            RectContains(track, x, y)) {
            r.region = HitTestResult::Scrollbar;
            r.sub_index = 2; // Sidebar, independent of pane scrollbars.
            return r;
        }
        std::vector<SidebarSlot> slots;
        std::vector<SidebarGroupBand> bands;
        LayoutSidebar(vm, sb, scale_, slots, &bands);
        const bool compact = SidebarRailLayout(sb.right - sb.left, scale_);
        for (int i = static_cast<int>(slots.size()) - 1; i >= 0; --i) {
            const auto& slot = slots[i];
            if (!vm.staging_tray_enabled && (slot.kind == SidebarSlot::TrayPanel ||
                slot.kind == SidebarSlot::TrayRelease || slot.kind == SidebarSlot::TrayClear)) continue;
            if (!RectContains(slot.rc, x, y)) continue;
            if (slot.kind == SidebarSlot::TrayRelease) {
                r.region = HitTestResult::TrayRelease;
                r.index = slot.batch;
                return r;
            }
            if (slot.kind == SidebarSlot::TrayClear) {
                r.region = HitTestResult::TrayClear;
                return r;
            }
            if (slot.kind == SidebarSlot::Rail) {
                // Narrow rail: a folded section is one icon row; clicking it
                // reopens the section.
                r.region = HitTestResult::SidebarHeader;
                r.index = slot.group;
                if (slot.group >= 0 && slot.group < static_cast<int>(vm.sidebar.size())) {
                    r.sidebar_section = vm.sidebar[slot.group].id;
                    r.label = vm.sidebar[slot.group].header;
                }
                return r;
            }
            if (slot.kind == SidebarSlot::Header) {
                const float action_left = slot.rc.right - 56.0f * scale_;
                const float action_right = slot.rc.right - 28.0f * scale_;
                r.sidebar_action = vm.sidebar[slot.group].add_action;
                r.region = r.sidebar_action != SidebarAddAction::None &&
                           x >= action_left && x < action_right
                    ? HitTestResult::SidebarHeaderAction : HitTestResult::SidebarHeader;
                r.index = slot.group;
                r.sidebar_section = vm.sidebar[slot.group].id;
                r.label = vm.sidebar[slot.group].header;
                return r;
            }
            if (slot.kind == SidebarSlot::TrayPanel) {
                // Card stack: only the top live card is interactive (the
                // peeking layers are decoration); ghosts are inert. Footer
                // pager buttons page through the stack.
                if (!compact) {
                    const TrayDeckView& deck = vm.tray_deck;
                    if (deck.live_count > 0) {
                        const std::wstring index_text = TrayIndexText(deck);
                        const TrayFooterGeom f = TrayFooterGeometry(slot.rc, scale_,
                            deck.total_count, compositor_ ? MeasureTextWidth(
                                compositor_->DwriteFactory(), compositor_->SmallFormat(),
                                index_text) : 30.0f * scale_);
                        if (f.pager && RectContains(f.prev, x, y)) {
                            r.region = HitTestResult::TrayPrev;
                            return r;
                        }
                        if (f.pager && RectContains(f.next, x, y)) {
                            r.region = HitTestResult::TrayNext;
                            return r;
                        }
                        const TrayStackGeom g = TrayStackGeometry(slot.rc, scale_, deck.thumb_dip);
                        for (int c = 0; c < deck.live_count; ++c) {
                            const TrayCardView& card = deck.cards[static_cast<size_t>(c)];
                            if (card.ghost || card.depth > 0.5f) continue;
                            bool close_zone = false;
                            if (!TrayCardHit(g, card, deck.spread, x, y, &close_zone)) continue;
                            if (close_zone) {
                                r.region = HitTestResult::TrayItemRemove;
                                r.index = card.batch;
                                r.sub_index = card.sub;
                            } else {
                                r.region = HitTestResult::TrayCard;
                                r.index = c; // display index (hover identity)
                            }
                            return r;
                        }
                    }
                }
                return r;
            }
            if (slot.kind == SidebarSlot::Item || slot.kind == SidebarSlot::Drive ||
                slot.kind == SidebarSlot::Tag) {
                if (slot.group >= 0 && slot.item >= 0) {
                    const auto& item = vm.sidebar[slot.group].items[slot.item];
                    if (item.exiting || y >= slot.rc.top +
                        (slot.rc.bottom - slot.rc.top) * item.presence) continue;
                    if (!compact && item.expandable &&
                        RectContains(SidebarExpandRect(slot.rc, scale_), x, y)) {
                        r.region = HitTestResult::SidebarItemExpand;
                        r.index = slot.run;
                        r.path = item.path;
                        return r;
                    }
                    r.path = item.path;
                }
                r.region = HitTestResult::SidebarItem;
                r.index = slot.run;
                if (slot.group >= 0 && slot.group < static_cast<int>(vm.sidebar.size())) {
                    r.sidebar_section = vm.sidebar[slot.group].id;
                    r.sidebar_item = slot.item;
                    if (slot.item >= 0 &&
                        slot.item < static_cast<int>(vm.sidebar[slot.group].items.size()))
                        r.label = vm.sidebar[slot.group].items[slot.item].label;
                }
                return r;
            }
        }
        // Empty space that sits inside a section reports that section: the
        // right-click menu must match what the cursor is over. Space below every
        // section keeps index -1 and falls back to the pane-wide menu.
        r.region = HitTestResult::SidebarBlank;
        for (const auto& band : bands) {
            if (y >= band.top && y < band.bottom) { r.index = band.group; break; }
        }
        // Report the section too, so callers can key off ids everywhere.
        if (r.index >= 0 && r.index < static_cast<int>(vm.sidebar.size()))
            r.sidebar_section = vm.sidebar[static_cast<size_t>(r.index)].id;
        return r;
    }

    if (vm.terminal) {
        const auto panel = DetailsPanelRect(rect.right, rect.bottom);
        if (panel.right > panel.left && y >= panel.top && y < panel.bottom &&
            x >= panel.left - 4 * scale_ && x < rect.right - margin_) {
            r.region = x < panel.left + 4 * scale_ ? HitTestResult::DetailsResize
                : RectContains(TerminalCloseRect(rect.right, rect.bottom), x, y) ? HitTestResult::TerminalClose
                : HitTestResult::TerminalBody;
            return r;
        }
    }

    // Details panel (right edge): its interactive rects come from the same
    // layout the draw path uses.
    if (vm.details_visible) {
        const D2D1_RECT_F panel = DetailsPanelRect(rect.right, rect.bottom);
        if (panel.right > panel.left && std::abs(x - panel.left) <= 4.0f * scale_ &&
            y >= panel.top && y < panel.bottom) {
            r.region = HitTestResult::DetailsResize;
            return r;
        }
        if (panel.right > panel.left && x >= panel.left && x < std::min(panel.right, rect.right - margin_) &&
            y >= panel.top && y < panel.bottom) {
            const DetailsHitRects hitRects = DetailsLayout(vm.details, panel);
            if (RectContains(hitRects.cloud_download, x, y)) { r.region = HitTestResult::DetailsCloudDownload; return r; }
            if (RectContains(hitRects.preview, x, y)) { r.region = HitTestResult::DetailsPreview; return r; }
            if (RectContains(hitRects.preview_toggle, x, y)) { r.region = HitTestResult::DetailsPreviewToggle; return r; }
            if ((vm.details.preview_only && vm.details.preview_enabled) ||
                !RectContains(hitRects.scroll_clip, x, y)) return r;
            if (RectContains(hitRects.preview_enable, x, y)) { r.region = HitTestResult::DetailsPreviewEnable; return r; }
            if (RectContains(hitRects.rename, x, y)) { r.region = HitTestResult::DetailsRename; return r; }
            if (RectContains(hitRects.open, x, y)) { r.region = HitTestResult::DetailsOpen; return r; }
            if (RectContains(hitRects.star, x, y)) { r.region = HitTestResult::DetailsStar; return r; }
            if (RectContains(hitRects.new_tab, x, y)) { r.region = HitTestResult::DetailsNewTab; return r; }
            if (RectContains(hitRects.copy_path, x, y)) { r.region = HitTestResult::DetailsCopyPath; return r; }
            if (RectContains(hitRects.more, x, y)) { r.region = HitTestResult::DetailsMore; return r; }
            if (RectContains(hitRects.sections[2].content_clip, x, y)) {
                if (RectContains(hitRects.tag_add, x, y)) { r.region = HitTestResult::DetailsTagAdd; return r; }
                for (size_t i = 0; i < hitRects.preset_chips.size(); ++i) {
                    if (RectContains(hitRects.preset_chips[i], x, y)) {
                        r.region = HitTestResult::DetailsPresetTag;
                        r.index = hitRects.preset_ids[i];
                        return r;
                    }
                }
            }
            if (RectContains(hitRects.sections[1].content_clip, x, y)) {
                if (RectContains(hitRects.attr_advanced, x, y)) { r.region = HitTestResult::DetailsAttrToggle; r.index = 2; return r; }
                if (RectContains(hitRects.attr_readonly, x, y)) { r.region = HitTestResult::DetailsAttrToggle; r.index = 0; return r; }
                if (RectContains(hitRects.attr_hidden, x, y)) { r.region = HitTestResult::DetailsAttrToggle; r.index = 1; return r; }
            }
            if (RectContains(hitRects.sections[3].content_clip, x, y) &&
                RectContains(hitRects.security_change, x, y)) {
                r.region = HitTestResult::DetailsSecurityChange;
                return r;
            }
            for (const auto& def : kDetailsSections) {
                if (RectContains(hitRects.sections[def.id].header, x, y)) {
                    r.region = HitTestResult::DetailsSection;
                    r.index = def.id;
                    return r;
                }
            }
            return r; // panel surface swallows the click
        }
    }

    // Pane content (one or more split leaves).
    D2D1_RECT_F content = ContentRect(rect.right, rect.bottom);
    if (x < content.left || x >= content.right || y < content.top || y >= content.bottom) return r;

    for (int i = 0; i < static_cast<int>(vm.splitters.size()); ++i) {
        const auto& sp = vm.splitters[static_cast<size_t>(i)];
        if (x >= sp.hit_rect.left && x < sp.hit_rect.right &&
            y >= sp.hit_rect.top && y < sp.hit_rect.bottom) {
            r.region = HitTestResult::Splitter;
            r.index = i;
            return r;
        }
    }

    auto hitPaneBounds = [&](const PaneViewModel& paneVm, const D2D1_RECT_F& paneRect, int paneIndex, bool focused) -> HitTestResult {
        // Header controls use the full pane; below the header the column
        // view narrows the regular list to its body.
        D2D1_RECT_F paneRc = paneRect;
        HitTestResult out;
        out.pane_index = paneIndex;
        if (x < paneRc.left || x >= paneRc.right || y < paneRc.top || y >= paneRc.bottom)
            return out;
        if (paneVm.is_home) {
            out.region = HitTestResult::Pane;
            if (RectContains(MakeHomeLayout(paneVm, paneRect, scale_).customize, x, y)) {
                out.region = HitTestResult::HomeCustomize;
                return out;
            }
            D2D1_RECT_F track{}, thumb{}; float max_scroll = 0;
            if (PaneScrollbarGeometry(paneVm, paneRect, track, thumb, max_scroll) && RectContains(track, x, y)) {
                out.region = HitTestResult::Scrollbar;
                return out;
            }
            const int group = HitHomeGroup(paneVm, paneRect, scale_, x, y);
            if (HitHomeNetworkSettings(paneVm, paneRect, scale_, x, y)) {
                out.region = HitTestResult::HomeNetworkSettings;
                return out;
            }
            if (group >= 0) {
                out.region = HitTestResult::HomeGroup;
                out.index = group;
                return out;
            }
            const int card = HitHomeCard(paneVm, paneRect, scale_, x, y);
            if (card >= 0) {
                out.region = HitTestResult::HomeCard;
                out.index = card;
                out.path = paneVm.home_cards[static_cast<size_t>(card)].path;
                out.label = paneVm.home_cards[static_cast<size_t>(card)].label;
                return out;
            }
            return out;
        }
        const D2D1_RECT_F detailsRc = PaneDetailsRect(paneRc);
        if (compositor_ && ContainsPt(ChangeTitleRect(paneRc, PaneHeaderTextRect(paneRc).right, pane_header_height_, paneVm.title_change_badge, scale_, compositor_, paneVm.header_text), x, y)) {
            out.region = HitTestResult::ChangeBadge; out.index = -1; return out;
        }
        if (focused && paneVm.header_controls_opacity > 0.05f) {
            const D2D1_RECT_F buttons[] = {detailsRc, PaneMediumIconsRect(paneRc), PaneSplitButtonRect(paneRc), PaneViewButtonRect(paneRc)};
            const HitTestResult::Region actions[] = {HitTestResult::PaneDetails, HitTestResult::PaneMediumIcons, HitTestResult::SplitButton, HitTestResult::PaneViewButton};
            for (int i=0;i<4;++i) if (RectContains(buttons[i],x,y)) {
                out.region=actions[i]; out.index=paneIndex; return out;
            }
        }
        if (y >= paneRect.top + pane_header_height_ && paneVm.column_strip.Active()) {
            if (HitTestColumnStrip(paneVm, paneRect, x, y, out)) return out;
            paneRc = PaneBodyBounds(paneVm, paneRect);
        }
        const float banner = PaneBannerHeight(paneVm, paneRc.right - paneRc.left, scale_, compositor_);
        if (paneVm.listing_failed && y >= paneRc.top + pane_header_height_ &&
            y < paneRc.top + pane_header_height_ + banner &&
            BannerRevealOpacity(paneVm.banner_expansion, banner / scale_) > 0.05f) {
            const auto recovery = MakeListingBannerAction(paneVm, PaneListRect(paneVm, paneRect),
                paneRc.top + pane_header_height_, banner, scale_);
            if (recovery.region != HitTestResult::None && RectContains(recovery.bounds, x, y)) {
                out.region = recovery.region;
                out.index = paneIndex;
                out.control_bounds = recovery.bounds;
                return out;
            }
        }
        if ((paneVm.is_content_search || !paneVm.network_search_root.empty()) && banner > 0 &&
            BannerRevealOpacity(paneVm.banner_expansion, banner / scale_) > 0.05f) {
            const float action_width = SearchBannerActionWidth(paneRc.right - paneRc.left - 16 * scale_, scale_, !paneVm.network_search_root.empty());
            if (x >= paneRc.right - 8 * scale_ - action_width && x < paneRc.right - 8 * scale_ &&
                y >= paneRc.top + pane_header_height_ && y < paneRc.top + pane_header_height_ + banner - 4 * scale_) {
                out.region = paneVm.network_search_root.empty() ? HitTestResult::ContentIndexManage : HitTestResult::NetworkSearchAdd;
                out.path = paneVm.network_search_root;
                return out;
            }
        }
        const float extra = PaneExtraTop(paneVm, scale_, paneRc.right - paneRc.left, compositor_);
        const float recentTop = paneRc.top + pane_header_height_ + banner;
        const float filterExtra = (paneVm.is_recent ? kRecentControlsDip * scale_ : 0.0f) +
                                  (paneVm.is_query_search ? kSearchFiltersDip * scale_ : 0.0f);
        const float changesTop = recentTop + filterExtra;
        if (paneVm.is_changes && y >= changesTop && y < changesTop + 36 * scale_) {
            const float cw = std::max(1.0f, (paneRc.right - paneRc.left - 16 * scale_) / 3);
            const int chip = static_cast<int>((x - paneRc.left - 8 * scale_) / cw);
            if (chip >= 0 && chip < 3 && (chip < 2 || paneVm.change_has_more)) {
                out.region = chip == 0 ? HitTestResult::ChangeTimeFilter : chip == 1 ? HitTestResult::ChangeTypeFilter : HitTestResult::ChangeMore;
                out.index = chip; return out;
            }
        }
        const float columnTop = changesTop + (paneVm.is_changes ? 36 * scale_ : 0);
        float listTop = paneRc.top + pane_header_height_ + extra +
                        (ShowsColumnHeader(paneVm.view_mode) ? column_header_height_ : 0.0f);
        if (y >= paneRc.top && y < paneRc.top + pane_header_height_) {
            out.region = HitTestResult::PaneHeader;
            return out;
        }
        if (paneVm.is_recent && y >= recentTop && y < columnTop) {
            for (int i = 0; i < 3; ++i) {
                if (RectContains(RecentFilterRect(
                        paneRc, pane_header_height_ + banner, scale_, i), x, y)) {
                    out.region = HitTestResult::RecentFilter;
                    out.index = i;
                    return out;
                }
            }
            if (RectContains(RecentClearRect(
                    paneRc, pane_header_height_ + banner, scale_), x, y)) {
                out.region = HitTestResult::RecentClear;
                out.index = paneIndex;
                return out;
            }
            out.region = HitTestResult::Pane;
            return out;
        }
        if (paneVm.is_query_search && y >= recentTop && y < recentTop + kSearchFiltersDip * scale_) {
            std::wstring labels[5];
            FillSearchFilterChipLabels(paneVm.search_query, labels);
            float widths[5]{};
            SearchFilterChipWidthsPx(painter_, scale_, labels, widths);
            for (int i = 0; i < 5; ++i) {
                if (RectContains(SearchFilterRect(
                        paneRc, pane_header_height_ + banner, scale_, i, widths), x, y)) {
                    out.region = HitTestResult::SearchFilter;
                    out.index = i;
                    out.control_bounds = SearchFilterRect(
                        paneRc, pane_header_height_ + banner, scale_, i, widths);
                    return out;
                }
            }
            out.region = HitTestResult::Pane;
            return out;
        }
        if (ShowsColumnHeader(paneVm.view_mode) && y >= columnTop && y < listTop) {
            HitTestColumnHeader(paneVm, paneRc, x, out);
            return out;
        }
        if (y >= listTop && y < paneRc.bottom) {
            if (paneVm.search_retaining_results) {
                out.region = HitTestResult::Pane;
                return out;
            }
            if (!paneVm.loading && paneVm.EntryCount() == 0 && !paneVm.date_groups && !paneVm.is_changes &&
                (paneVm.listing_failed || !paneVm.filter_text.empty() ||
                 (!paneVm.differences_only && paneVm.is_file_system && paneVm.can_create))) {
                const auto rows = D2D1::RectF(paneRc.left, listTop, paneRc.right, paneRc.bottom);
                const PaneEmptyLayout emptyLayout = paneVm.listing_failed ?
                    MakeListingFailureLayout(rows, scale_) : !paneVm.filter_text.empty() ?
                    MakePaneEmptyLayout(rows, scale_, true) : MakeEmptyFolderLayout(rows, scale_, true);
                if (emptyLayout.show_action && RectContains(emptyLayout.action, x, y)) {
                    out.index = paneIndex;
                    out.control_bounds = emptyLayout.action;
                    if (paneVm.listing_failed) out.region = ListingPrimaryAction(paneVm);
                    else if (!paneVm.filter_text.empty()) out.region = HitTestResult::FilterClear;
                    else {
                        const float divider = emptyLayout.action.right - fluent::SplitButtonSpec::MenuWidthDip * scale_;
                        out.region = x < divider ? HitTestResult::PaneEmptyNewFolder : HitTestResult::PaneEmptyNewMenu;
                    }
                    return out;
                }
            }
            if (paneVm.view_mode == ViewMode::List &&
                y >= paneRc.bottom - 12.0f * scale_ &&
                MaxScrollXForPane(paneVm, paneRect) > 0.0f) {
                out.region = HitTestResult::Scrollbar;
                out.sub_index = 1;
                return out;
            }
            if (x >= paneRc.right - 14.0f * scale_) {
                out.region = HitTestResult::Scrollbar;
                return out;
            }
            const auto list_bounds = PaneListRect(paneRc, extra, paneVm.view_mode);
            if (const int source = ViewModeIconFromPoint(paneVm, list_bounds, x, y); source >= 0) {
                out.region = HitTestResult::Row;
                out.index = source;
                return out;
            }
            const auto layout = MakeFileLayout(paneVm, list_bounds, paneVm.scroll_x, paneVm.scroll_y);
            if (!paneVm.loading) {
                const int group = layout.GroupHeaderHit(x, y);
                if (group >= 0) {
                    out.region = HitTestResult::FileGroupHeader;
                    out.index = group;
                    out.control_bounds = layout.GroupHeaderRect(static_cast<size_t>(group));
                    return out;
                }
            }
            int idx = FileItemFromPoint(paneVm, layout, list_bounds, x, y);
            if(idx>=0 && paneVm.content_results && !paneVm.content_results->Ready(static_cast<size_t>(idx))) {
                paneVm.content_results->Prefetch(static_cast<size_t>(idx));
                out.region=HitTestResult::Pane; return out;
            }
            if (idx >= 0) {
                if (const auto* reflow = ItemReflowFor(paneVm, list_bounds)) {
                    if (reflow->HitTest(x, y) != idx) { out.region = HitTestResult::Pane; return out; }
                }
                if (idx != paneVm.rename_index) {
                    int viewRow = paneVm.ViewIndex(idx);
                    if (viewRow >= 0 && compositor_ && compositor_->DwriteFactory()) {
                        const auto& list = list_bounds;
                        const DetailsColumnLayout columns = DetailsColumns(list, paneVm);
                        const D2D1_RECT_F nameRc = layout.NameRect(viewRow);
                        const D2D1_RECT_F cell = layout.ItemRect(viewRow);
                        const ListEntryView& entry = MakeVisibleEntry(paneVm, static_cast<size_t>(idx));
                        const auto display_name = DisplayRowName(paneVm, entry);
                        if (ShowsFolderSize(paneVm.view_mode) && paneVm.folder_size_actions.contains(idx) &&
                            ContainsPt(layout.FolderSizeRect(viewRow), x, y)) {
                            out.region = HitTestResult::RowFolderSize; out.index = idx; return out;
                        }
                        const std::vector<int>* tagIndices = paneVm.tag_catalog
                            ? paneVm.tag_catalog->TagIndicesForPath(entry.path) : nullptr;
                        size_t tagCount = tagIndices ? tagIndices->size() : 0;
                        if (!tagIndices && paneVm.tag_dots) {
                            const auto found = paneVm.tag_dots->find(idx);
                            if (found != paneVm.tag_dots->end()) tagCount = found->second.size();
                        }
                        const bool rowHot = paneVm.hover_index == idx ||
                            (paneVm.selected_index == idx && paneVm.selected_count == 1);
                        const bool showActions = paneVm.view_mode == ViewMode::Details && idx != paneVm.rename_index &&
                            (rowHot || entry.starred);
                        const auto changeIt = paneVm.change_badges.find(idx);
                        const ChangeBadge* change = changeIt != paneVm.change_badges.end() && HasChangeBadge(changeIt->second) ? &changeIt->second : nullptr;
                        const bool grid = IsPhotoView(paneVm.view_mode) || paneVm.view_mode == ViewMode::ExtraLargeIcons ||
                            paneVm.view_mode == ViewMode::LargeIcons || paneVm.view_mode == ViewMode::MediumIcons;
                        if (change && grid) {
                            const float bw = std::min(ChangeBadgeWidth(*change, scale_, compositor_), cell.right - cell.left - 12 * scale_);
                            const float bx = (cell.left + cell.right - bw) * 0.5f;
                            if (ContainsPt(D2D1::RectF(bx, cell.top + 2 * scale_, bx + bw, cell.top + 20 * scale_), x, y)) {
                                out.region = HitTestResult::ChangeBadge; out.index = idx; return out;
                            }
                        }
                        const float badgeW = change && !grid ? ChangeBadgeWidth(*change, scale_, compositor_) : !entry.badge.empty()
                            ? std::min(108.0f * scale_, painter_.MeasureTagWidth(entry.badge))
                            : 0.0f;
                        const bool rowSnippet = !entry.snippet.empty();
                        const DetailsNameLine nameLine =
                            MakeDetailsNameLine(nameRc, cell, scale_, rowSnippet);
                        const NameTrail trail = LayoutNameTrail(
                            nameRc.left, nameLine.y, nameLine.h,
                            paneVm.view_mode == ViewMode::Details ? columns.DividerX(0) - margin_ : nameRc.right, cell.top, cell.bottom, scale_,
                            display_name, static_cast<int>(std::min<size_t>(3, tagCount)), badgeW,
                            showActions, showActions && paneVm.hover_index == idx && entry.is_dir,
                            showActions && rowHot,
                            compositor_, compositor_->DwriteFactory(), compositor_->FileNameFormat(), change != nullptr,
                            paneVm.view_mode == ViewMode::Details ? (entry.is_dir ? 3 : 2) : 0,
                            NameMatchRanges(display_name, NameHighlightTerms(paneVm.filter_text,
                                paneVm.is_search ? paneVm.search_query : L"")), paneVm.row_action_mask);
                        if (change && !grid && ContainsPt(trail.badge, x, y)) {
                            out.region = HitTestResult::ChangeBadge; out.index = idx; return out;
                        }
                        if (ContainsPt(trail.star, x, y)) {
                            out.region = HitTestResult::RowStar;
                            out.index = idx;
                            return out;
                        }
                        if (ContainsPt(trail.new_tab, x, y)) {
                            out.region = HitTestResult::RowNewTab;
                            out.index = idx;
                            return out;
                        }
                        if (ContainsPt(trail.more, x, y)) {
                            out.region = HitTestResult::RowMore;
                            out.index = idx;
                            return out;
                        }
                    }
                }
                out.region = HitTestResult::Row;
                out.index = idx;
            } else {
                out.region = HitTestResult::Pane;
            }
            return out;
        }
        out.region = HitTestResult::Pane;
        return out;
    };

    if (!vm.pane_slots.empty()) {
        for (int i = 0; i < static_cast<int>(vm.pane_slots.size()); ++i) {
            const auto& slot = vm.pane_slots[static_cast<size_t>(i)];
            if (x >= slot.rect.left && x < slot.rect.right &&
                y >= slot.rect.top && y < slot.rect.bottom) {
                return hitPaneBounds(slot.pane, slot.rect, i, slot.focused);
            }
        }
        return r;
    }
    return hitPaneBounds(vm.pane, content, 0, true);
}

} // namespace pulse::ui
