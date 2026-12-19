// SPDX-License-Identifier: Apache-2.0

#include "../app/app_internal.h"
#include "../app/context_menu.h"
#include "../common/user_storage.h"
#include "../ui/photo_layout.h"
#include "../ui/file_view_menu.h"
#include "../ui/smooth_scroll.h"
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace {
using namespace pulse;
using ui::ViewMode;
namespace disk = std::filesystem;
int failures = 0;

void Check(bool ok, const char* label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    failures += !ok;
}

void Geometry() {
    for (int i = 0; i < model::kViewModeCount; ++i) {
        const auto saved = ui::ViewModeFromIndex(i);
        const auto mode = ui::PickerViewMode(ui::ParseViewMode(ui::ViewModeName(saved)));
        const int index = ui::ViewModeIndex(mode);
        Check(index >= 0 && static_cast<size_t>(index) < std::size(ui::kFileViewChoices) &&
            (IsPhotoView(saved) ? index == ui::kGridViewSizeCount - 1 - PhotoSize(saved) : mode == saved),
            "picker restores a supported view and preserves its size tier");
    }
    for (const float height : {400.0f, 750.0f}) {
        const ui::ViewLayout layout(ViewMode::PhotosExtraLarge, {0, 0, 820, height}, 100, 0, 0, 1);
        const auto [first, last] = layout.VisibleRange();
        const auto hit = layout.HitTest(60, height - 10);
        Check(hit >= first && hit <= last && last + 1 < 100 &&
            layout.ItemRect(last + 1).top >= height,
            "partially visible tall photo row is included without animation overscan");
    }
    int remainder = 0;
    Check(!ui::ViewModeForWheel(ViewMode::Photos, 40, remainder) &&
        ui::ViewModeForWheel(ViewMode::Photos, 80, remainder) == ViewMode::PhotosExtraLarge &&
        ui::ViewModeForWheel(ViewMode::PhotosExtraLarge, -480, remainder) == ViewMode::PhotosSmall &&
        ui::ViewModeForWheel(ViewMode::PhotosSmall, -120, remainder) == ViewMode::PhotosSmall &&
        ui::ViewModeForWheel(ViewMode::Content, -120, remainder) == ViewMode::Content,
        "partial, reverse and multiple wheel steps stay within their layout");
    const D2D1_RECT_F viewport{16, 70, 984, 570};
    constexpr int count = 100000;
    auto photos = std::make_shared<ui::PhotoLayout>(count, 968.0f, 1.0f, ViewMode::Photos);
    constexpr float ratios[]{2, 0.75f, 1, 1.5f, 0.6f, 1.8f};
    for (int i = 0; i < 120; ++i) photos->SetAspect(i, ratios[i % 6]);
    photos->Commit();
    auto view = [&](float offset) {
        return ui::ViewLayout(ViewMode::Photos, viewport, count, 0, offset, 1, 0, nullptr, nullptr, false, photos);
    };
    const auto top = view(0);
    bool valid = true;
    for (int i = 0; i < 120; ++i) {
        const auto icon = top.IconRect(i);
        const auto cell = top.ItemRect(i);
        const auto label = top.NameRect(i);
        valid &= std::abs((icon.right - icon.left) / (icon.bottom - icon.top) - ratios[i % 6]) < 0.002f &&
            cell.left >= viewport.left && cell.right <= viewport.right &&
            icon.bottom < label.top && label.bottom < cell.bottom;
    }
    Check(valid, "mixed portrait and landscape rows preserve ratios and leave room for captions");
    Check(top.IndexForKey(0, VK_DOWN) == 5 && top.IndexForKey(5, VK_UP) == 0 &&
        top.IndexForKey(0, VK_NEXT) > 5 && top.IndexForKey(3, VK_END) == count - 1 &&
        top.IndexForKey(3, VK_HOME) == 0, "vertical navigation follows the nearest column across irregular rows");
    const auto end = view(top.MaxScrollY());
    Check(end.VisibleRange().second == count - 1 && end.VisibleRange().first > count - 100 &&
        std::abs(end.ItemRect(count - 1).bottom - viewport.bottom) < 1,
        "random jump to the last page in a 100k folder stays bounded");
    ui::SmoothScroll scroll;
    float offset = 0;
    scroll.ScrollBy(offset, 600, top.MaxScrollY(), 500, 1, true);
    valid = true;
    float peak = 0;
    for (uint64_t t = 17; t < 1500; t += 16) {
        if (t == 81) scroll.ScrollBy(offset, -170, top.MaxScrollY(), 500, t, true);
        scroll.Tick(offset, top.MaxScrollY(), t, true);
        peak = std::max(peak, offset);
        const auto layout = view(offset);
        const auto [first, last] = layout.VisibleRange();
        for (int i = first; i <= last; ++i) {
            const auto icon = layout.IconRect(i);
            const float y = (icon.top + icon.bottom) / 2;
            if (y < viewport.top || y >= viewport.bottom) continue;
            valid &= layout.HitTest((icon.left + icon.right) / 2, y) == i &&
                layout.HitTest(layout.ItemRect(i).left + 1, y) < 0;
        }
    }
    Check(valid && peak > offset && offset > 0 && !scroll.Pending(),
        "geometry follows intermediate and reversed scrolling, gutters remain clear and motion stops");
    const ui::ViewLayout empty(ViewMode::Photos, viewport, 0, 0, 0, 1);
    Check(empty.MaxScrollY() == 0 && empty.HitTest(100, 100) == -1 &&
        empty.IndexForKey(0, VK_DOWN) == -1, "empty photo pane has no hit or focus target");
}

// Tiny deterministic landscapes give the real preview host a mixture of
// widths and heights without relying on installed sample pictures.
void Sample(const disk::path& file, int w, int h, int variant) {
    BITMAPFILEHEADER header{};
    BITMAPINFOHEADER info{};
    header.bfType = 0x4d42;
    header.bfOffBits = sizeof(header) + sizeof(info);
    info.biSize = sizeof(info);
    info.biWidth = w;
    info.biHeight = -h;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biSizeImage = w * h * 4;
    header.bfSize = header.bfOffBits + info.biSizeImage;
    std::ofstream stream(file, std::ios::binary);
    stream.write(reinterpret_cast<const char*>(&header), sizeof(header));
    stream.write(reinterpret_cast<const char*>(&info), sizeof(info));
    const uint32_t skies[]{0xFFAACA, 0x7ACDDC, 0xFFBC76, 0x9396D9, 0xA7D5A1};
    const uint32_t hills[]{0x8B466E, 0x236D82, 0xCC6034, 0x554A92, 0x377161};
    std::vector<uint32_t> pixels;
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const int dx = x - w * (variant % 2 ? 2 : 1) / 3, dy = y - h / 3;
        const auto ridge = std::cos(x * 6.0 / w + variant);
        const auto color = y > h * (0.76 - 0.12 * ridge) ? 0x192E46u :
            y > h * (0.57 + 0.14 * ridge) ? hills[variant % 5] :
            dx * dx + dy * dy < h * h / 60 ? 0xFFF2B8u : skies[variant % 5];
        pixels.push_back(0xff000000u | color);
    }
    stream.write(reinterpret_cast<const char*>(pixels.data()), info.biSizeImage);
}

void Render(const disk::path& root) {
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = s.searchHistory.persist = false;
    s.hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Photo layout", WS_POPUP,
        -30000, -30000, 1320, 860, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!s.hwnd || !s.compositor.Init(s.hwnd)) {
        Check(false, "initialize hidden renderer");
        if (s.hwnd) DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        return;
    }
    s.renderer.SetCompositor(&s.compositor);
    s.renderer.SetIconNotifyWindow(s.hwnd);
    s.window_tabs.EnsureDefault();
    s.pane = s.window_tabs.Active()->FocusedPane();
    s.pane->header_animation.opacity = 1;
    auto& tab = *ActiveTab(s);
    const auto folder = root / L"Landscapes";
    disk::create_directories(folder);
    auto entries = std::make_shared<std::vector<fs::DirEntry>>();
    for (int i = 0; i < 28; ++i) {
        const auto file = folder / (L"Landscape " + std::to_wstring(i + 101) + L".bmp");
        const int widths[]{320, 144, 192, 288, 128, 360, 216};
        Sample(file, widths[i % 7], 192, i);
        auto& entry = entries->emplace_back();
        entry.full_path = file.wstring();
        entry.name = file.filename().wstring();
        entry.size = disk::file_size(file);
        entry.attrs = FILE_ATTRIBUTE_NORMAL;
    }
    s.appPrefs.image_folder_view = 3;
    const auto path = fs::NormalizePath(folder.wstring());
    StartLoadingPath(s, tab, path);
    app::WorkResult result{};
    result.path = path;
    result.snapshot = entries;
    result.generation = tab.pending_generation ? tab.pending_generation : 42;
    result.sort_column = tab.sort_column;
    result.sort_direction = tab.sort_direction;
    result.image_folder = true;
    ApplyWorkerResult(s, result);
    Check(tab.view_mode == ViewMode::Photos && !s.appPrefs.folder_views.Find(path),
        "image-folder default opens photos without saving an explicit override");
    tab.SelectOnly(1);
    for (int pass = 0; pass < 3; ++pass) {
        const bool dark = pass == 1;
        s.appPrefs.vertical_tabs = pass == 2;
        s.scale = dark ? 1.5f : 1.0f;
        l10n::SetLanguage(dark ? L"en-US" : L"zh-CN");
        s.renderer.SetScale(s.scale);
        s.compositor.RecreateTextFormats(s.scale);
        const int width = dark ? 1420 : 1320, height = dark ? 1060 : 860;
        s.compositor.Resize(width, height);
        const auto rect = D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height));
        auto vm = BuildVm(s, false);
        vm.dark = dark;
        auto draw = [&] {
            auto* dc = s.compositor.Dc();
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0));
            s.renderer.Render(vm, rect, ui::MakeTheme(dark, ui::HexColor(0x0078D4)));
            return SUCCEEDED(dc->EndDraw());
        };
        bool drawn = draw();
        const auto cache = s.renderer.SharedThumbnailCache();
        bool aligned = true;
        const auto ready = [&] {
            if (vm.pane_slots.empty()) return false;
            const auto& slot = vm.pane_slots.front();
            const auto list = s.renderer.PaneListRect(slot.pane, slot.rect);
            const auto layout = s.renderer.MakeFileLayout(slot.pane, list, 0, 0);
            for (int i = 0; i < static_cast<int>(entries->size()); ++i) {
                if (layout.IconRect(i).top >= list.bottom) break;
                const auto cell = layout.ItemRect(i);
                const auto painted = s.renderer.EmbeddedFileItemRect(slot.pane, layout, list, i);
                aligned &= painted.left == cell.left && painted.right == cell.right &&
                    painted.top == cell.top && painted.bottom == cell.bottom;
                const auto& e = (*entries)[i];
                if (!cache->CachedThumbnailAspect(e.full_path, e.attrs, ui::PhotoPixels(ViewMode::Photos, s.scale), 0, e.size))
                    return false;
            }
            return true;
        };
        const auto limit = GetTickCount64() + 8000;
        while (drawn && !ready() && GetTickCount64() < limit) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 30, QS_ALLINPUT);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
            drawn &= draw();
        }
        Check(ready(), "real preview-host thumbnails reach the renderer");
        Check(aligned, "photo paint bounds follow the layout as thumbnail sizes arrive");
        const auto file = root / (pass == 2 ? L"vertical.png" : dark ? L"dark.png" : L"light.png");
        Check(drawn && draw() && s.renderer.VerticalTabs() == s.appPrefs.vertical_tabs &&
            s.compositor.SaveSnapshot(file.c_str()), "render and capture the photo pane with the requested tab layout");
        if (!vm.pane_slots.empty()) {
            const auto& slot = vm.pane_slots.front();
            const auto list = s.renderer.PaneListRect(slot.pane, slot.rect);
            const auto layout = s.renderer.MakeFileLayout(slot.pane, list, 0, 0);
            const auto first = layout.IconRect(0);
            const auto second = layout.IconRect(1);
            const auto hit = s.renderer.HitTest(vm, rect, (second.left + second.right) / 2, (second.top + second.bottom) / 2);
            Check(first.right - first.left > first.bottom - first.top && second.right - second.left < second.bottom - second.top &&
                hit.region == ui::HitTestResult::Row && hit.index == 1, "actual portrait selection matches the thumbnail bounds");
        } else Check(false, "active pane layout");
    }
    {
        ui::FluentMenu menu;
        Check(menu.Create(s.hwnd, &s.compositor, 1), "initialize the photo view menu");
        menu.SetTheme(false, ui::HexColor(0x0078D4));
        Check(menu.SaveDebugSnapshot((root / L"menu.png").c_str(),
            app::BuildViewMenu(ViewMode::Photos, false, false)), "capture the photo menu and size slider");
    }
    DispatchMenuCommand(s, app::CmdPhotoViewBase + 1);
    app::AppPrefs reloaded;
    Check(tab.view_mode == ViewMode::PhotosMedium && tab.selected_index == 1 &&
        reloaded.FromJson(s.appPrefs.ToJson()) && reloaded.image_folder_view == 3 &&
        reloaded.folder_views.Find(path) == ViewMode::PhotosMedium, "photo size command preserves selection and persists per folder");
    tab.current_path = app::MakeSettingsPath(app::SettingsController::PageName(6));
    s.settings.SelectPage(6);
    s.appPrefs.vertical_tabs = false;
    l10n::SetLanguage(L"en-US");
    // Capture Settings as a fresh surface, without an outgoing photo frame.
    s.renderer.ReleaseHiddenWindowResources();
    auto settings = BuildVm(s, false);
    const auto bounds = D2D1::RectF(0, 0, 1320, 860);
    settings.settings_scroll = s.renderer.SettingsDestinationOffset(settings,
        static_cast<int>(l10n::StringId::ImageFolderView), bounds.right, bounds.bottom);
    s.compositor.Dc()->BeginDraw();
    s.renderer.Render(settings, bounds, ui::MakeTheme(false, ui::HexColor(0x0078D4)));
    Check(SUCCEEDED(s.compositor.Dc()->EndDraw()) && s.compositor.SaveSnapshot((root / L"settings.png").c_str()),
        "capture the image-folder default setting");
    const auto controls = s.renderer.SettingsControls(settings, bounds);
    Check(std::any_of(controls.begin(), controls.end(), [&](const ui::HitTestResult& control) {
        if (control.region != ui::HitTestResult::SettingsImageFolderView || control.index != 3) return false;
        const auto area = control.control_bounds;
        auto hit = s.renderer.HitTest(settings, bounds, (area.left + area.right) / 2, (area.top + area.bottom) / 2);
        return hit.region == control.region && hit.index == 3;
    }), "the fourth image-folder segment has a matching hit target");
    s.renderer.SharedThumbnailCache()->Reset();
    s.watches.Stop();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
}
}

int wmain() {
    using namespace pulse;
    OleInitialize(nullptr);
    const auto root = disk::absolute(L"bench_data/photo-view");
    disk::create_directories(root / L"profile");
    storage::OverrideDefaultRootForTesting((root / L"profile").wstring());
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    Geometry();
    const auto choices = app::BuildViewMenu(ui::ViewMode::Photos, false, false);
    Check(choices.size() >= 2 && choices[0].selected_choice == 5 && choices[0].choices.size() == 6 &&
        choices[0].choices[5].text == L"照片" && !choices[0].choices[5].glyph.empty() && choices[1].enabled &&
        choices[1].selected_choice == 2 && choices[1].choices.size() == 4 &&
        choices[1].choices[0].command == app::CmdPhotoViewBase, "photo menu selection and slider");
    Render(root);
    OleUninitialize();
    return failures ? 1 : 0;
}
