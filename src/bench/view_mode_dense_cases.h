// SPDX-License-Identifier: Apache-2.0
#pragma once

inline int pulse::ui::ItemReflowUiTest::RunDenseViewModes() {
    int failures = 0;
    const auto check = [&](bool passed, const char* label) {
        std::printf("[%s] %s\n", passed ? "PASS" : "FAIL", label);
        failures += !passed;
    };
    SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", L"1");
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"STATIC", L"Dense view transition",
        WS_POPUP, -30000, -30000, 3440, 1440, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    {
        Compositor compositor;
        if (!hwnd || !compositor.Init(hwnd)) {
            check(false, "initialize dense view compositor");
            if (hwnd) DestroyWindow(hwnd);
            return 1;
        }
        auto owned_renderer = std::make_unique<MainRenderer>();
        auto& renderer = *owned_renderer;
        compositor.RecreateTextFormats(1);
        renderer.SetCompositor(&compositor);
        renderer.SetScale(1);
        renderer.SetDetailsPanelVisible(false);
        const auto theme = MakeTheme(false, HexColor(0x0078D4));
        {
            auto* dc = compositor.Dc();
            std::array<uint32_t, 16 * 16> pixels{};
            for (size_t i = 0; i < pixels.size(); ++i)
                pixels[i] = ((i / 16 + i % 16) % 3) ? 0x80804000u : 0xff15346au;
            ComPtr<ID2D1Bitmap1> bitmap;
            const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            check(SUCCEEDED(dc->CreateBitmap({16, 16}, pixels.data(), 16 * sizeof(uint32_t), properties, &bitmap)),
                "create an icon with translucent edges");
            if (bitmap.get()) {
                const auto frames = [&](bool direct) {
                    ViewModeTransition transition;
                    std::vector<std::vector<uint32_t>> result;
                    int recordings = 0;
                    const auto frame = [&](ViewMode mode, uint64_t now) {
                        const auto icon = mode == ViewMode::Details ? D2D1::RectF(4, 6, 20, 22) :
                            D2D1::RectF(36, 22, 68, 54);
                        dc->BeginDraw();
                        dc->Clear(theme.bg);
                        transition.Paint(dc, L"icon", mode, {0, 0, 80, 64}, {}, 1, now, true, false, [&] {
                            transition.Icon(dc, L"file", icon, 0, [&] {
                                ++recordings;
                                dc->DrawBitmap(bitmap.get(), &icon, 1.0f,
                                    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
                            }, direct ? bitmap.get() : nullptr);
                        });
                        check(SUCCEEDED(dc->EndDraw()), "draw Shell icon during view change and reversal");
                        result.push_back(view_mode_title::Pixels(compositor, {0, 0, 80, 64}));
                    };
                    frame(ViewMode::Details, 1000);
                    frame(ViewMode::MediumIcons, 1100);
                    frame(ViewMode::MediumIcons, 1175);
                    frame(ViewMode::Details, 1180);
                    frame(ViewMode::Details, 1240);
                    frame(ViewMode::Details, 1410);
                    check(recordings == (direct ? 0 : 6) && !transition.Pending(),
                        "simple bitmaps bypass recording and finish at the original view");
                    return result;
                };
                const auto reference = frames(false);
                const auto actual = frames(true);
                check(!reference.front().empty() && reference.front() != reference[2] && actual == reference,
                    "shared Shell bitmap matches the recorded image at rest, in motion and on reversal");
            }
        }
        {
            ViewModeTransition transition;
            auto mode = ViewMode::Details;
            const auto bounds = D2D1::RectF(0, 0, 640, 320);
            const auto icon_bounds = [&](int i) {
                const float offset = mode == ViewMode::Details ? 0.0f : 2.0f;
                const float left = 5.0f + (i % 20) * 24.0f + offset;
                const float top = 5.0f + (i / 20) * 20.0f + offset;
                return D2D1::RectF(left, top, left + 12, top + 12);
            };
            const auto frame = [&](uint64_t now) {
                auto* dc = compositor.Dc();
                dc->BeginDraw(); dc->Clear(D2D1::ColorF(0, 0, 0));
                transition.Paint(dc, L"overflow", mode, bounds, {}, 1, now, true, false, [&] {
                    ComPtr<ID2D1SolidColorBrush> brush;
                    dc->CreateSolidColorBrush(mode == ViewMode::Details ? D2D1::ColorF(1, 0, 0) :
                        D2D1::ColorF(0, 1, 0), &brush);
                    for (int i = 0; i <= static_cast<int>(ViewModeTransition::kMaxIcons); ++i) {
                        const auto icon = icon_bounds(i);
                        transition.Icon(dc, std::to_wstring(i), icon, i, [&] {
                            dc->FillRectangle(icon, brush.get());
                        });
                    }
                }, 0, 1 + static_cast<uint64_t>(mode));
                check(SUCCEEDED(dc->EndDraw()), "overflow frame has no Direct2D error");
            };
            frame(1000);
            int retained = 0;
            transition.RetainIcons([&](int source, float extent) {
                retained += source >= 0 && extent == 12;
            });
            check(retained == static_cast<int>(ViewModeTransition::kMaxIcons) + 1,
                "overflow icons retain thumbnail visibility despite the motion budget");
            mode = ViewMode::MediumIcons;
            frame(1100);
            check(transition.Pending(), "one icon over the budget keeps the transition active");
            frame(1265);
            const auto icon = icon_bounds(static_cast<int>(ViewModeTransition::kMaxIcons));
            const auto pixel_bounds = D2D1::RectF(icon.left + 3, icon.top + 3, icon.left + 4, icon.top + 4);
            const auto faded = view_mode_title::Pixels(compositor, pixel_bounds);
            check(faded.size() == 1 && (faded[0] & 0x00FF0000u) == 0 &&
                (faded[0] & 0x0000FF00u) > 0 && (faded[0] & 0x0000FF00u) < 0x0000FF00u,
                "overflow icon fades with decoration instead of popping or disappearing");
            check(transition.ReusedFrame() && transition.CachedIcons() <= ViewModeTransition::kMaxIcons * 2,
                "overflow preserves bounded reusable icon pictures");
            frame(1320);
            const auto settled = view_mode_title::Pixels(compositor, pixel_bounds);
            check(settled.size() == 1 && (settled[0] & 0x00FFFFFFu) == 0x0000FF00u,
                "settled overflow icon has full opacity");
        }
        {
            Reset(renderer);
            WindowViewModel vm;
            auto& pane = vm.pane;
            pane.is_file_system = true;
            pane.view_mode = ViewMode::Details;
            pane.group_mode = GroupMode::None;
            pane.navigation_owner = 1;
            pane.path = L"C:\\Motion";
            auto rows = std::make_shared<std::vector<fs::DirEntry>>(48);
            for (size_t i = 0; i < rows->size(); ++i) {
                auto& entry = rows->at(i);
                entry.name = L"Item " + std::to_wstring(i);
                entry.is_dir = true;
                entry.attrs = FILE_ATTRIBUTE_DIRECTORY;
            }
            pane.snapshot = rows;
            auto visible = std::make_shared<PaneViewModel::FilterMap>();
            for (int i = 0; i < 48; ++i) visible->push_back(i);
            pane.filter_map = visible;
            const auto frame = [&](uint64_t now) {
                auto* dc = compositor.Dc();
                dc->BeginDraw();
                dc->Clear(theme.bg);
                renderer.PruneHoverTracks();
                Draw(renderer, vm, {0, 0, 1100, 820}, theme, now);
                check(SUCCEEDED(dc->EndDraw()), "render a directory navigation frame");
                return ViewTransition(renderer).ReusedFrame();
            };
            frame(1000); frame(1300);
            pane.path += L"\\Child";
            ++pane.navigation_revision;
            pane.navigation_motion = SurfaceMotion::Forward;
            check(!frame(1400), "entering a different directory records its own rows");
            bool reused = false;
            for (uint64_t now = 1410; now <= 1450; now += 10) reused |= frame(now);
            check(reused && renderer.pane_surfaces_[0].pending, "stable incoming rows replay during navigation");
            auto reordered = std::make_shared<PaneViewModel::FilterMap>(*visible);
            std::swap(reordered->front(), reordered->back());
            pane.filter_map = reordered;
            check(!frame(1455), "a replacement visibility map with the same row count invalidates navigation replay");
            pane.details_column_dividers[0] = 180;
            check(!frame(1460), "resizing a column invalidates incoming rows");
            pane.cloud_status_column = true;
            check(!frame(1470) && !frame(1480), "live status cells are repainted during navigation");
            pane.cloud_status_column = false;
            pane.selected_index = 1; pane.selected_count = 1; ++pane.selection_revision;
            check(!frame(1490), "a selection change paints before the directory finishes entering");
            pane.hover_index = 0;
            check(!frame(1500), "row hover cannot reuse a stale incoming frame");
            pane.scroll_y = 48;
            check(!frame(1510) && !renderer.pane_surfaces_[0].pending,
                "scroll immediately takes over from directory motion and invalidates the previous frame");
            frame(1800);
            check(!frame(2000) && !renderer.SurfaceAnimating(), "settled browsing releases the animation chain");
        }
        for (const int width : {1100, 3440}) {
            const int height = width == 1100 ? 820 : 1440;
            compositor.Resize(width, height);
            const auto rect = D2D1::RectF(0, 0, static_cast<float>(width), static_cast<float>(height));
            for (const int count : {80, 10000}) for (const auto from : {ViewMode::Details, ViewMode::List}) {
                WindowViewModel vm;
                vm.pane.path = L"C:\\pulse-dense-view-fixture";
                vm.pane.header_text = L"View transitions";
                vm.pane.is_file_system = true;
                for (int i = 0; i < count; ++i) {
                    ListEntryView entry;
                    entry.name = L"Folder " + std::to_wstring(i);
                    entry.path = vm.pane.path + L"\\" + entry.name;
                    entry.is_dir = true;
                    entry.attrs = FILE_ATTRIBUTE_DIRECTORY;
                    vm.pane.entries.push_back(std::move(entry));
                }
                const auto frame = [&](uint64_t now) {
                    auto* dc = compositor.Dc();
                    dc->BeginDraw(); dc->Clear(theme.bg);
                    Draw(renderer, vm, rect, theme, now);
                    check(SUCCEEDED(dc->EndDraw()), "dense view frame has no Direct2D error");
                };
                const bool capture = width == 3440 && count == 10000 && from == ViewMode::List;
                const std::filesystem::path output = L".tmp/view-dense-snapshots";
                if (capture) std::filesystem::create_directories(output);
                Reset(renderer);
                vm.pane.view_mode = from;
                frame(1000); frame(1300);
                if (capture) check(WriteAnimationSnapshot(compositor, output / L"start.png"), "save dense source list");
                const auto old_icons = ViewTransition(renderer).CachedIcons();
                vm.pane.view_mode = ViewMode::MediumIcons;
                frame(1400);
                check(ViewTransition(renderer).Pending(), "dense list to icons preserves the transition");
                const auto started = std::chrono::steady_clock::now();
                int reused = 0;
                int stable_frames = 0;
                bool stable_reused = true;
                uint64_t previous_signature = 0;
                const auto signature = [&] {
                    return renderer.ViewModeFrameSignature(vm.pane, theme, true,
                        vm.hover_region, vm.hover_control_index);
                };
                for (uint64_t i = 1; i <= 20; ++i) {
                    const auto before = signature();
                    frame(1400 + i * 8);
                    reused += ViewTransition(renderer).ReusedFrame();
                    const auto after = signature();
                    if (before == after && before == previous_signature) {
                        ++stable_frames;
                        stable_reused &= ViewTransition(renderer).ReusedFrame();
                    }
                    previous_signature = before == after ? after : 0;
                }
                const auto elapsed = std::chrono::duration<double, std::milli>(
                    std::chrono::steady_clock::now() - started).count();
                check(stable_frames > 0 && stable_reused, "dense transition reuses every stable frame");
                std::printf("[DENSE_VIEW] width=%d count=%d from=%ls old_icons=%zu moving_icons=%zu reused=%d cpu_frame_ms=%.3f\n",
                    width, count, ViewModeName(from), old_icons, ViewTransition(renderer).CachedIcons(), reused, elapsed / 20);
                if (capture) {
                    check(WriteAnimationSnapshot(compositor, output / L"middle.png"), "save dense transition midpoint");
                }
                frame(1700);
                if (capture) check(WriteAnimationSnapshot(compositor, output / L"settled.png"), "save dense target grid");
                check(!ViewTransition(renderer).Pending(), "dense transition settles");
                check(ViewTransition(renderer).CachedIcons() <= ViewModeTransition::kMaxIcons,
                    "settled dense view keeps the independent icon budget");
            }
        }
        renderer.SetCompositor(nullptr);
    }
    DestroyWindow(hwnd);
    std::printf("dense view fixture: %d failures\n", failures);
    return failures ? 1 : 0;
}
