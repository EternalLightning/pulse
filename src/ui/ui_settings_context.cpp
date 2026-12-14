// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "ui_renderer.h"
#include "ui_renderer_internal.h"
#include "command_icons.h"

#include <algorithm>

namespace pulse::ui {
void MainRenderer::DrawSettingsContext(const WindowViewModel& vm,const D2D1_RECT_F& rect,const Theme& theme) {
    using I=l10n::StringId;
    const auto l=MakeSettingsLayout(vm,rect,scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(rect.right));
    painter_.DrawWrappedCaption(l10n::Get(I::ContextMenuDesc),D2D1::Point2F(l.ctx_intro.left,l.ctx_intro.top+6*scale_),
                                l.ctx_intro.right-l.ctx_intro.left,theme.text_secondary);
    if (l.ctx_error.bottom > l.ctx_error.top) {
        fluent::InfoBarSpec error;
        error.bounds = l.ctx_error;
        error.message = vm.settings_index_error;
        error.kind = fluent::InfoBarKind::Error;
        error.show_close = false;
        painter_.DrawInfoBar(error);
    }
    DrawCtxLayerCards(l.ctx_layer[0],l.ctx_layer[1],false,IsHovered(vm,HitTestResult::SettingsCtxPivot,5),theme);
    DrawSettingsPulseMenu(vm,rect,theme);
}

void MainRenderer::DrawSettingsPulseMenu(const WindowViewModel& vm,const D2D1_RECT_F& rect,const Theme& theme) {
    using I=l10n::StringId;
    const auto l=MakeSettingsLayout(vm,rect,scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(rect.right));
    if(l.pulse_card.bottom<=l.pulse_card.top) return;
    auto* dc=compositor_->Dc();
    auto fill=[&](const D2D1_RECT_F& r,float radius,const D2D1_COLOR_F& c) {
        ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(c,&b);
        if(b.get()) dc->FillRoundedRectangle(D2D1::RoundedRect(r,radius,radius),b.get());
    };
    auto stroke=[&](const D2D1_RECT_F& r,float radius,const D2D1_COLOR_F& c,float w) {
        ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(c,&b);
        if(b.get()) dc->DrawRoundedRectangle(D2D1::RoundedRect(r,radius,radius),b.get(),w);
    };
    auto hline=[&](float x0,float x1,float y,const D2D1_COLOR_F& c) {
        ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(c,&b);
        if(b.get()) dc->DrawLine(D2D1::Point2F(x0,y),D2D1::Point2F(x1,y),b.get(),1);
    };
    const float s=scale_;
    const bool high_contrast=IsHighContrast();
    const auto card=l.pulse_card;
    fill(card,8*s,high_contrast ? theme.surface_card : vm.dark ? theme.fill_input : WithAlpha(theme.surface_card,std::max(card_alpha_,0.65f)));
    stroke(card,8*s,theme.stroke_card,1);
    DrawIconText(card.left+16*s,card.top+20*s,24*s,24*s,L"\xE8FD",L"",theme.text_secondary,0.85f);
    painter_.DrawText(FitEndEllipsis(l10n::Get(I::ContextPulseMenu),l.pulse_title.right-l.pulse_title.left,[&](const std::wstring& value) {
        return CellTextWidth(value);
    }),l.pulse_title,compositor_->TextFormat(),theme.text);
    painter_.DrawWrappedCaption(l10n::Get(I::ContextPulseMenuDesc),D2D1::Point2F(l.pulse_description.left,l.pulse_description.top),
        l.pulse_description.right-l.pulse_description.left,theme.text_secondary);
    // Restore also clears the three surfaces' custom orders.
    {
        bool any=vm.settings_builtin_hidden!=0;
        for(int i=0;i<static_cast<int>(model::BuiltinMenuSurface::Count);++i) any|=PulseMenuOrderCustom(vm,static_cast<model::BuiltinMenuSurface>(i));
        const bool hot=any && IsHovered(vm,HitTestResult::SettingsToggle,67);
        if(hot) fill(l.pulse_restore,4*s,theme.fill_hover);
        painter_.DrawText(l10n::Get(I::RestoreDefaults),l.pulse_restore,
                          compositor_->SmallFormat(),high_contrast && hot ? theme.text_selected : any ? theme.accent_ink : theme.text_disabled,fluent::HorizontalAlignment::Center);
    }
    // Presets.
    const auto active=model::BuiltinMenuPresetFor(vm.settings_builtin_hidden);
    static constexpr I kPresetName[]={I::ContextPresetSlim,I::ContextPresetStandard,I::ContextPresetFull,I::ContextPresetCustom};
    static constexpr I kPresetDesc[]={I::ContextPresetSlimDesc,I::ContextPresetStandardDesc,I::ContextPresetFullDesc,I::ContextPresetCustomDesc};
    for(int i=0;i<4;++i) {
        const auto r=l.pulse_preset[i];
        const bool on=static_cast<int>(active)==i;
        if(i==0 || r.top!=l.pulse_preset[i-1].top) {
            int last=i;
            while(last<3 && l.pulse_preset[last+1].top==r.top) ++last;
            painter_.DrawSegmentedTrack(D2D1::RectF(r.left,r.top,l.pulse_preset[last].right,r.bottom));
        }
        fluent::SegmentedItemSpec item{};
        item.bounds=r;item.text=l10n::Get(kPresetName[i]);item.shared_track=true;
        item.state.checked=on;item.state.enabled=i<3 || on;
        item.state.hovered=i<3 && IsHovered(vm,HitTestResult::SettingsToggle,60+i);
        DrawSettingsSegment(vm, item);
    }
    painter_.DrawWrappedCaption(l10n::Get(kPresetDesc[static_cast<int>(active)]),
        D2D1::Point2F(l.pulse_preset_description.left,l.pulse_preset_description.top),
        l.pulse_preset_description.right-l.pulse_preset_description.left,theme.text_secondary);
    // Surface tabs.
    static constexpr I kTabs[]={I::ContextTabItem,I::ContextTabBackground,I::ContextTabRow};
    for(int i=0;i<3;++i) {
        const auto r=l.pulse_tab[i];
        if(i==0 || r.top!=l.pulse_tab[i-1].top) {
            int last=i;
            while(last<2 && l.pulse_tab[last+1].top==r.top) ++last;
            painter_.DrawSegmentedTrack(D2D1::RectF(r.left,r.top,l.pulse_tab[last].right,r.bottom));
        }
        const bool on=vm.settings_context_tab==i;
        fluent::SegmentedItemSpec item{};
        item.bounds=r;item.text=l10n::Get(kTabs[i]);item.shared_track=true;
        item.state.checked=on;item.state.hovered=IsHovered(vm,HitTestResult::SettingsToggle,64+i);
        DrawSettingsSegment(vm, item);
    }
    // Rows (list order = menu order of the selected surface).
    const auto rows=model::BuiltinMenuOrderedRows(PulseMenuSurface(vm),PulseMenuOrder(vm));
    for(size_t k=0;k<rows.size();++k) {
        const auto& row=rows[k];
        D2D1_RECT_F r{};
        bool on=true,hot=false;int hit=-1;
        if(row.fixed!=model::BuiltinFixedRow::None) {
            r=l.pulse_fixed[row.fixed==model::BuiltinFixedRow::Open ? 0 : 1];
        } else {
            const size_t i=vm.settings_builtin_first+static_cast<size_t>(row.item);
            if(i>=l.context_rows.size()||i>=vm.settings_items.size()) continue;
            r=l.context_rows[i];on=vm.settings_items[i].on;hit=100+static_cast<int>(i);
            hot=IsHovered(vm,HitTestResult::SettingsToggle,hit);
        }
        if(r.bottom<=r.top) continue;
        if(k>0) hline(r.left,r.right,r.top,theme.stroke_divider);
        if(hot) {
            const auto hover_row=D2D1::RectF(r.left-8*s,r.top+2*s,r.right+8*s,r.bottom-2*s);
            if(high_contrast) stroke(hover_row,4*s,theme.stroke_input_bottom,1);
            else fill(hover_row,4*s,theme.fill_hover);
        }
        const auto label = row.item == model::BuiltinMenuItem::Paste
            ? l10n::Pick(L"粘贴、粘贴快捷方式、粘贴为文件", L"Paste, Paste shortcut, Paste as file")
            : model::BuiltinMenuRowLabel(row);
        const bool shared=hit>=0 && vm.settings_context_tab!=2 && model::BuiltinMenuShared(row.item);
        const float label_right=r.right-(hit<0 ? 120 : 60)*s;
        const auto shown=FitEndEllipsis(label,label_right-r.left,[&](const std::wstring& value) {return CellTextWidth(value);});
        painter_.DrawText(shown,D2D1::RectF(r.left,r.top,label_right,shared ? r.top+28*s : r.bottom),compositor_->TextFormat(),theme.text);
        if(hit<0) {
            const auto note=l10n::Get(I::ContextAlwaysShown);
            const float w=CellTextWidth(note,true)+8*s;
            painter_.DrawText(note,D2D1::RectF(r.right-w-2*s,r.top,r.right,r.bottom),compositor_->SmallFormat(),theme.text_secondary);
            DrawIconText(r.right-w-22*s,r.top+14*s,16*s,16*s,L"\xE72E",L"",theme.text_secondary,0.7f);
        } else {
            if(shared) {
                painter_.DrawText(l10n::Get(I::ContextShared),D2D1::RectF(r.left,r.top+26*s,r.right-60*s,r.bottom),compositor_->SmallFormat(),theme.text_secondary);
            }
            fluent::ControlState state{};state.checked=on;state.hovered=hot;
            const float cy=(r.top+r.bottom)*0.5f;
            DrawSettingsSwitch(vm, L"context:"+std::to_wstring(hit),D2D1::RectF(r.right-44*s,cy-16*s,r.right,cy+16*s),state);
        }
    }
    // Live preview built from the same rows the real menu keeps. Movable
    // rows show a grip on hover and can be dragged to a new place.
    const auto pv=l.pulse_preview;
    if(pv.bottom<=pv.top) return;
    if(vm.settings_context_tab!=2)
        painter_.DrawText(l10n::Get(vm.settings_context_tab==1 ? I::ContextPreviewBackground : I::ContextPreviewItem),
                          D2D1::RectF(pv.left,pv.top,pv.right,pv.top+18*s),compositor_->SmallFormat(),theme.text_secondary);
    if(l.pulse_order_reset.right>l.pulse_order_reset.left) {
        const auto label=l10n::Get(I::ContextOrderReset);
        const float w=CellTextWidth(label,true);
        const bool hot=IsHovered(vm,HitTestResult::SettingsToggle,kSettingsMenuOrderReset);
        if(hot)
            fill(D2D1::RectF(l.pulse_order_reset.right-w-8*s,l.pulse_order_reset.top,l.pulse_order_reset.right+4*s,l.pulse_order_reset.bottom),4*s,theme.fill_hover);
        painter_.DrawText(label,D2D1::RectF(l.pulse_order_reset.right-w-2*s,l.pulse_order_reset.top,l.pulse_order_reset.right+2*s,l.pulse_order_reset.bottom),
                          compositor_->SmallFormat(),high_contrast && hot ? theme.text_selected : theme.accent_ink);
    }
    const auto box=PulsePreviewBox(pv,s);
    fill(D2D1::RectF(box.left+1*s,box.top+2*s,box.right+1*s,box.bottom+3*s),8*s,D2D1::ColorF(0,0,0,0.06f));
    fill(box,8*s,theme.surface_flyout);
    stroke(box,8*s,theme.stroke_card,1);
    painter_.DrawText(l10n::Get(vm.settings_context_tab==2 ? I::ContextOrderHintRow : I::ContextOrderHint),
                      D2D1::RectF(box.left+2*s,box.bottom+6*s,box.right,pv.bottom),compositor_->SmallFormat(),theme.text_secondary);
    const auto pl=LayoutPulsePreview(vm,box,s);
    auto hovered=[&](const model::BuiltinMenuRow& row) {
        return !pl.dragging && IsHovered(vm,HitTestResult::SettingsToggle,PulseMenuRowHit(row));
    };
    auto grip=[&](float x,float cy,const D2D1_COLOR_F& color) {
        ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(color,&b);
        if(!b.get()) return;
        for(int col=0;col<2;++col) for(int k=-1;k<=1;++k)
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x+col*3.5f*s,cy+k*4.5f*s),1.1f*s,1.1f*s),b.get());
    };
    auto ghost_card=[&](const D2D1_RECT_F& g) {
        fill(D2D1::RectF(g.left-1*s,g.top+3*s,g.right+1*s,g.bottom+6*s),7*s,D2D1::ColorF(0.16f,0.2f,0.35f,0.08f));
        fill(D2D1::RectF(g.left,g.top+1*s,g.right,g.bottom+3*s),6*s,D2D1::ColorF(0.16f,0.2f,0.35f,0.08f));
        fill(g,6*s,theme.surface_flyout);
        stroke(g,6*s,theme.stroke_card,1);
    };
    auto insertion=[&](float x0,float y0,float x1,float y1) {
        ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(theme.accent,&b);
        if(!b.get()) return;
        dc->DrawLine(D2D1::Point2F(x0,y0),D2D1::Point2F(x1,y1),b.get(),2*s);
        ComPtr<ID2D1SolidColorBrush> inner;dc->CreateSolidColorBrush(theme.surface_flyout,&inner);
        if(inner.get()) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x0,y0),3.5f*s,3.5f*s),inner.get());
        dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(x0,y0),3*s,3*s),b.get(),1.5f*s);
    };
    if(vm.settings_context_tab==2) {
        // One list row with the hover buttons that stay on.
        const auto row=D2D1::RectF(box.left+8*s,box.top+12*s,box.right-8*s,box.bottom-12*s);
        fill(row,4*s,theme.fill_hover);
        DrawIconText(row.left+8*s,row.top+6*s,20*s,20*s,L"\xE8A5",L"",high_contrast ? theme.text_selected : theme.text_secondary,0.8f);
        painter_.DrawText(L"notes.txt",D2D1::RectF(row.left+36*s,row.top,row.right-90*s,row.bottom),compositor_->TextFormat(),high_contrast ? theme.text_selected : theme.text);
        for(const auto& v:pl.rows) {
            if(hovered(v.row)) fill(v.rect,4*s,theme.fill_pressed);
            DrawIconText(v.rect.left+4*s,v.rect.top+4*s,16*s,16*s,v.row.glyph,L"",high_contrast ? theme.text_selected : theme.text_secondary,0.75f);
        }
        if(pl.dragging) {
            const float x=(pl.gap.left+pl.gap.right)*0.5f;
            insertion(x,pl.gap.top+1*s,x,pl.gap.bottom-1*s);
            ghost_card(pl.ghost);
            DrawIconText(pl.ghost.left+4*s,pl.ghost.top+4*s,16*s,16*s,pl.drag_row.glyph,L"",theme.text,0.8f);
        }
        return;
    }
    auto draw_row=[&](const model::BuiltinMenuRow& row,const D2D1_RECT_F& rect,bool highlighted) {
        const auto foreground=highlighted ? theme.text_selected : theme.text;
        const auto secondary=highlighted ? theme.text_selected : theme.text_secondary;
        float y=rect.top;
        if(row.item==model::BuiltinMenuItem::Tags) {
            static constexpr D2D1_COLOR_F kSwatch[]={{0.93f,0.27f,0.27f,1},{0.96f,0.56f,0.13f,1},{0.13f,0.73f,0.38f,1},{0.92f,0.70f,0.03f,1},{0.66f,0.33f,0.97f,1},{0.23f,0.51f,0.96f,1},{0.58f,0.64f,0.72f,1}};
            float sx=rect.left+16*s;
            for(const auto& c:kSwatch) {
                ComPtr<ID2D1SolidColorBrush> b;dc->CreateSolidColorBrush(c,&b);
                if(b.get()) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx+5*s,y+kPulsePreviewSwatches*s*0.5f),5*s,5*s),b.get());
                sx+=28*s;
            }
            y+=kPulsePreviewSwatches*s;
        }
        const auto r=D2D1::RectF(rect.left,y,rect.right,y+kPulsePreviewRow*s);
        if(row.fixed==model::BuiltinFixedRow::Strip) {
            static constexpr const wchar_t* kStrip[]={L"\xE8C6",L"\xE8C8",L"\xE8AC",L"\xE74D"};
            float sx=r.left+28*s;
            for(const auto* g:kStrip) {
                painter_.DrawGlyph(g, D2D1::RectF(sx, r.top+9*s, sx+16*s, r.top+25*s), foreground, false);
                sx+=44*s;
            }
            return;
        }
        const auto* glyph = row.glyph;
        using enum model::BuiltinMenuItem;
        if (row.item == Properties || row.item == FolderProperties) glyph = command_icons::kPropertiesGlyph;
        else if (row.item == CopyPath) glyph = command_icons::kCopyPathGlyph;
        else if (row.item == NewMenu) glyph = command_icons::kNewItemGlyph;
        if (glyph) painter_.DrawGlyph(glyph,
            D2D1::RectF(r.left+10*s, r.top+9*s, r.left+26*s, r.top+25*s), foreground, false);
        const auto label = row.item == Tags ? l10n::Get(I::TagsEllipsis) :
            row.item == SelectCommands ? l10n::Get(I::SelectionMenu) : model::BuiltinMenuRowLabel(row);
        const float label_right=row.submenu ? r.right-28*s : row.shortcut ? r.right-20*s-CellTextWidth(row.shortcut,true) : r.right-8*s;
        const auto shown=FitEndEllipsis(label,label_right-r.left-36*s,[&](const std::wstring& value) {return CellTextWidth(value,true);});
        painter_.DrawText(shown,D2D1::RectF(r.left+36*s,r.top,label_right,r.bottom),compositor_->SmallFormat(),foreground);
        if(row.submenu) {
            DrawIconText(r.right-22*s,r.top+11*s,12*s,12*s,L"\xE76C",L"",secondary,0.7f);
        } else if(row.shortcut) {
            const float w=CellTextWidth(row.shortcut,true);
            painter_.DrawText(row.shortcut,D2D1::RectF(r.right-10*s-w,r.top,r.right-6*s,r.bottom),compositor_->SmallFormat(),secondary);
        }
    };
    const float x0=box.left+6*s,x1=box.right-6*s;
    for(const auto& v:pl.rows) {
        const bool fixed=v.row.fixed!=model::BuiltinFixedRow::None;
        if(hovered(v.row)) {
            if(!fixed) {
                fill(v.rect,4*s,theme.fill_hover);
                grip(box.left+7*s,(v.rect.top+v.rect.bottom)*0.5f,high_contrast ? theme.text_selected : theme.text_secondary);
            } else {
                // Open and the action strip stay on top: a lock where the grip would be.
                DrawIconText(box.left+3*s,(v.rect.top+v.rect.bottom)*0.5f-6*s,12*s,12*s,L"\xE72E",L"",theme.text_secondary,0.7f);
            }
        }
        draw_row(v.row,v.rect,high_contrast && !fixed && hovered(v.row));
        if(v.separator_after)
            hline(x0+4*s,x1-4*s,v.rect.bottom+kPulsePreviewSeparator*s*0.5f,theme.stroke_divider);
    }
    if(pl.dragging) {
        const float y=(pl.gap.top+pl.gap.bottom)*0.5f;
        insertion(x0+2*s,y,x1-2*s,y);
        ghost_card(pl.ghost);
        draw_row(pl.drag_row,pl.ghost,false);
        grip(box.left+7*s,(pl.ghost.top+pl.ghost.bottom)*0.5f,theme.text_secondary);
    }
}

float MainRenderer::SettingsMenuRowStart(const WindowViewModel& vm,const D2D1_RECT_F& rect,int item) {
    const auto l=MakeSettingsLayout(vm,rect,scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(rect.right));
    if(l.pulse_preview.bottom<=l.pulse_preview.top) return NAN;
    WindowViewModel still=vm;still.settings_menu_drag=-1;
    for(const auto& r:LayoutPulsePreview(still,PulsePreviewBox(l.pulse_preview,scale_),scale_).rows)
        if(r.row.fixed==model::BuiltinFixedRow::None && static_cast<int>(r.row.item)==item)
            return vm.settings_context_tab==2 ? r.rect.left : r.rect.top;
    return NAN;
}

model::BuiltinMenuOrder MainRenderer::SettingsMenuDropOrder(const WindowViewModel& vm,const D2D1_RECT_F& rect,float x,float y) {
    const auto l=MakeSettingsLayout(vm,rect,scale_,title_bar_height_,status_height_,&painter_, EffectiveSidebarWidth(rect.right));
    const auto pv=l.pulse_preview;
    const float slack=40*scale_;
    if(pv.bottom<=pv.top || x<pv.left-slack || x>pv.right+slack || y<pv.top-slack || y>pv.bottom+slack) return {};
    const auto pl=LayoutPulsePreview(vm,PulsePreviewBox(pv,scale_),scale_);
    return pl.dragging ? pl.order : model::BuiltinMenuOrder{};
}
}
