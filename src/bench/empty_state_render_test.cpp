// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ui/ui_renderer_internal.h"
#include "../ui/listing_recovery.h"
#include "../app/app_internal.h"
#include "../common/windows_compat.h"
#include "../common/resource_ids.h"
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <vector>

namespace pulse::ui {
struct EmptyStateRenderTest {
    static void SetMotion(MainRenderer& renderer, bool enabled) { renderer.motion_enabled_ = enabled; }
    static float MeasureButtonWidth(MainRenderer& renderer, std::wstring_view text) {
        return renderer.painter_.MeasureButtonWidth(text);
    }
    static bool FilterArtLoaded(MainRenderer& renderer, bool invalid) {
        const auto it = renderer.fluent_svgs_.find(invalid ? IDR_INVALID_FILTER_SVG : IDR_NO_FILTER_RESULTS_SVG);
        if (it == renderer.fluent_svgs_.end() || !it->second.get()) return false;
        const auto size = it->second->GetViewportSize();
        return size.width == 320.0f && size.height == 240.0f;
    }
};
}

namespace {
using namespace pulse::ui;

bool ReadPixels(Compositor& compositor, const D2D1_RECT_F& bounds,
                std::vector<unsigned char>& pixels) {
    auto* dc = compositor.Dc();
    ComPtr<ID2D1Image> image;
    ComPtr<ID2D1Bitmap1> target, readback;
    dc->GetTarget(&image);
    if (!image.get() || FAILED(image->QueryInterface(IID_PPV_ARGS(&target)))) return false;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        target->GetPixelFormat(), 96, 96);
    if (FAILED(dc->CreateBitmap(target->GetPixelSize(), nullptr, 0, props, &readback)) ||
        FAILED(readback->CopyFromBitmap(nullptr, target.get(), nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(readback->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;
    const auto size = target->GetPixelSize();
    const int left = std::clamp(static_cast<int>(std::floor(bounds.left)), 0, static_cast<int>(size.width));
    const int right = std::clamp(static_cast<int>(std::ceil(bounds.right)), left, static_cast<int>(size.width));
    const int top = std::clamp(static_cast<int>(std::floor(bounds.top)), 0, static_cast<int>(size.height));
    const int bottom = std::clamp(static_cast<int>(std::ceil(bounds.bottom)), top, static_cast<int>(size.height));
    pixels.clear();
    pixels.reserve(static_cast<size_t>(right - left) * (bottom - top) * 4);
    for (int y = top; y < bottom; ++y) {
        const auto* row = mapped.bits + static_cast<size_t>(y) * mapped.pitch + left * 4;
        pixels.insert(pixels.end(), row, row + (right - left) * 4);
    }
    readback->Unmap();
    return !pixels.empty();
}

int CheckPickerIllustrations() {
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
        L"Picker illustration fixture", WS_POPUP, -30000, -30000, 640, 480,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    int failures = 0;
    {
        Compositor compositor;
        if (!window || !compositor.Init(window, true)) {
            failures = 1;
        } else {
            compositor.Resize(640, 480);
            fluent::Painter painter(&compositor);
            const auto rows = D2D1::RectF(0, 0, 640, 480);
            for (const bool filtered : {false, true}) {
                const auto size = filtered ? D2D1::SizeF(320, 240) : D2D1::SizeF(512, 360);
                const auto layout = MakePaneEmptyLayout(rows, 1.0f, false, size.width / size.height, false);
                auto* dc = compositor.Dc();
                dc->BeginDraw();
                dc->Clear(D2D1::ColorF(D2D1::ColorF::White));
                const bool drawn = painter.BeginFrame(Theme{}) && painter.DrawSvgResource(
                    filtered ? IDR_NO_FILTER_RESULTS_SVG : IDR_EMPTY_FOLDER_SVG, layout.art, nullptr, size, 0.68f);
                std::vector<unsigned char> pixels;
                const bool rendered = SUCCEEDED(dc->EndDraw()) && drawn && ReadPixels(compositor, layout.art, pixels);
                size_t visible = 0;
                for (size_t i = 0; i + 3 < pixels.size(); i += 4) {
                    if (pixels[i] < 245 || pixels[i + 1] < 245 || pixels[i + 2] < 245) ++visible;
                }
                const bool passed = rendered && visible > pixels.size() / 40 &&
                    layout.title.top >= layout.art.bottom && layout.title.bottom <= rows.bottom;
                std::printf("[%s] picker %s illustration renders above its label\n", passed ? "PASS" : "FAIL",
                    filtered ? "filter" : "empty folder");
                failures += !passed;
            }
        }
    }
    if (window) DestroyWindow(window);
    return failures ? 1 : 0;
}

void CheckListingActions(pulse::AppState& s, pulse::app::Tab& left, pulse::app::Tab& right,
                         const std::function<void(bool, const char*)>& check,
                         const std::filesystem::path& output) {
    using namespace pulse;
    const auto network = fs::NormalizePath(LR"(\\offline.invalid\team\projects\2026\quarterly-review\reports)");
    const auto restricted = fs::NormalizePath(LR"(C:\Projects\2026\Design review\Confidential)");
    auto fail = [&](app::Tab& tab, const std::wstring& path, DWORD code, bool cached = false) {
        tab.NavigateTo(path);
        tab.SetSnapshot(nullptr);
        tab.loading = true;
        app::WorkResult result{};
        result.path = path;
        result.generation = tab.pending_generation = tab.applied_generation + 1;
        result.sort_column = tab.sort_column;
        result.sort_direction = tab.sort_direction;
        result.folder_sort = app::FolderSortModeFromInt(s.appPrefs.folder_sort_mode);
        if (cached) {
            auto rows = std::make_shared<std::vector<fs::DirEntry>>(1);
            rows->front().name = L"cached.txt";
            result.snapshot = rows;
            result.final = false;
            ApplyWorkerResult(s, result);
            result.final = true;
            result.snapshot.reset();
        }
        result.error = true;
        result.error_code = code;
        ApplyWorkerResult(s, result);
    };
    auto probe = [&](fs::NetStatus status, DWORD error) {
        fs::UncProbeResult result;
        result.probe_id = s.probe_scheduler.Begin(network);
        result.unc = network;
        result.status = status;
        result.error_code = error;
        ApplyUncProbeResult(s, result);
    };
    left.NavigateTo(network);
    left.loading = false;
    left.SetSnapshot(nullptr);
    probe(fs::NetStatus::Offline, ERROR_BAD_NETPATH);
    check(left.ListingErrorKind() == fs::PathError::Offline && left.net_readonly,
        "a failed network probe exposes offline recovery");
    probe(fs::NetStatus::Online, ERROR_SUCCESS);
    check(!left.listing_failed && !left.net_readonly && left.banner_message.empty(),
        "a successful probe clears its own failure and stale action");
    fail(left, network, ERROR_ACCESS_DENIED);
    probe(fs::NetStatus::Online, ERROR_SUCCESS);
    probe(fs::NetStatus::Offline, ERROR_TIMEOUT);
    check(left.ListingErrorKind() == fs::PathError::AccessDenied && left.net_readonly &&
        left.ListingFailureDetails().starts_with(LR"(\\offline.invalid\team\)") &&
        left.ListingFailureDetails().find(L"0x80070005") != std::wstring::npos,
        "late reachability results cannot erase the actual UNC denial, full path or error code");
    fail(right, restricted, ERROR_TIMEOUT);
    check(right.ListingErrorKind() == fs::PathError::Provider,
        "a local timeout does not claim a network disconnect");
    for (const bool dark : {false, true}) {
        const float scale = dark ? 1.5f : 1.0f;
        const float width = dark ? 800.0f : 1100.0f;
        const float height = dark ? 480.0f : 720.0f;
        s.scale = scale;
        s.darkMode = dark;
        l10n::SetLanguage(dark ? L"en-US" : L"zh-CN");
        s.compositor.RecreateTextFormats(scale);
        s.compositor.Resize(static_cast<int>(width * scale), static_cast<int>(height * scale));
        s.renderer.SetScale(scale);
        const auto rect = D2D1::RectF(0, 0, width * scale, height * scale);
        for (const bool cached : {false, true}) {
            left.filter_text.clear();
            fail(left, network, ERROR_NETWORK_UNREACHABLE, cached);
            fail(right, restricted, ERROR_ACCESS_DENIED);
            right.filter_text = L"size:invalid";
            const auto vm = BuildVm(s, false);
            check(vm.pane_slots.size() == 2 && !s.renderer.MotionEnabled(),
                "disabled-motion split-pane failure fixture exposes both panes");
            if (vm.pane_slots.size() != 2) continue;
            const auto& denied = vm.pane_slots[1].pane;
            check(!denied.filter_error.empty() && denied.listing_error == fs::PathError::AccessDenied &&
                ListingFailureTitle(denied) == (dark ? L"Access denied" : L"无权访问此文件夹") &&
                right.ListingFailureDetails().starts_with(ClipboardPath(restricted) + L"\r\n") &&
                right.ListingFailureDetails().find(L"0x80070005") != std::wstring::npos,
                "localized permission failure keeps the original filter and prepares full copyable details");
            auto* dc = s.compositor.Dc();
            dc->BeginDraw();
            dc->Clear(D2D1::ColorF(0, 0));
            s.renderer.Render(vm, rect, MakeTheme(dark, HexColor(0x0078D4)));
            const std::wstring name = std::wstring(cached ? L"cached-" : L"offline-") +
                (dark ? L"en-dark-150.png" : L"zh-light-100.png");
            check(SUCCEEDED(dc->EndDraw()) && s.compositor.SaveSnapshot((output / name).c_str()),
                "save mixed network and permission recovery view");
            for (int i = 0; i < 2; ++i) {
                const auto& slot = vm.pane_slots[static_cast<size_t>(i)];
                const auto rows = s.renderer.PaneListRect(slot.pane, slot.rect);
                const auto center = MakeListingFailureLayout(rows, scale);
                const auto banner = MakeListingBannerAction(slot.pane, rows,
                    slot.rect.top + s.renderer.PaneHeaderHeight(), 36 * scale, scale);
                auto hit = [&](D2D1_RECT_F button, HitTestResult::Region region) {
                    const auto point = s.renderer.HitTest(vm, rect, (button.left + button.right) * 0.5f,
                        (button.top + button.bottom) * 0.5f);
                    return point.region == region && point.pane_index == i &&
                        EmptyStateRenderTest::MeasureButtonWidth(s.renderer, ListingActionLabel(region)) <=
                            button.right - button.left;
                };
                if (i == 0 && cached) {
                    check(left.net_readonly && slot.pane.EntryCount() == 1 && !slot.pane.can_create &&
                        banner.primary && hit(banner.bounds, HitTestResult::PaneEmptyRetry),
                        "cached rows remain visible and read-only with retry in their own banner");
                } else {
                    check(center.show_action && center.action.bottom <= rows.bottom &&
                        hit(center.action, i ? HitTestResult::PaneErrorCopyDetails : HitTestResult::PaneEmptyRetry),
                        "primary copy or retry label fits its own visible hit target");
                    check(!banner.primary && hit(banner.bounds, i ? HitTestResult::PaneEmptyRetry :
                        HitTestResult::PaneErrorCopyDetails), "secondary recovery uses its pane's banner");
                }
            }
            if (dark) {
                auto& split = *s.window_tabs.Active()->root;
                split.ratio = 0.12f;
                const auto narrow = BuildVm(s, false);
                split.ratio = 0.5f;
                const auto& slot = narrow.pane_slots.front();
                const auto rows = s.renderer.PaneListRect(slot.pane, slot.rect);
                const auto banner = MakeListingBannerAction(slot.pane, rows,
                    slot.rect.top + s.renderer.PaneHeaderHeight(), 36 * scale, scale);
                const auto hit = s.renderer.HitTest(narrow, rect, (banner.bounds.left + banner.bounds.right) * 0.5f,
                    (banner.bounds.top + banner.bounds.bottom) * 0.5f);
                check(banner.icon_only && hit.pane_index == 0 &&
                    hit.region == (cached ? HitTestResult::PaneEmptyRetry : HitTestResult::PaneErrorCopyDetails) &&
                    hit.control_bounds.right - hit.control_bounds.left == 32 * scale,
                    "narrow pane keeps a distinct 32 DIP recovery button");
                fluent::InfoBarSpec bar;
                bar.bounds = D2D1::RectF(rows.left + 8 * scale, banner.bounds.top,
                    banner.bounds.right, banner.bounds.bottom);
                bar.show_close = false;
                bar.title = slot.pane.banner_title;
                const auto measure = [&](std::wstring_view text) {
                    return typography::MeasureLine(&s.compositor, s.compositor.TextFormat(), text);
                };
                FitListingBanner(bar, slot.pane, banner, scale, measure);
                const auto text = bar.TextBounds(scale);
                check(bar.title == (cached ? L"Read-only" : L"Offline") &&
                    measure(bar.title) <= text.right - text.left && text.right <= banner.bounds.left,
                    "the full narrow offline or read-only title fits before the recovery icon");
                if (!cached) {
                    const auto message = MakeListingFailureLayout(rows, scale).message;
                    const auto measure_path = [&](std::wstring_view value) {
                        return typography::MeasureLine(&s.compositor, s.compositor.SmallFormat(), value);
                    };
                    const auto path = ListingFailurePath(slot.pane.path, message.right - message.left, measure_path);
                    check(path.ends_with(L"reports") && measure_path(path) <= message.right - message.left,
                        "narrow UNC error text keeps the distinctive final folder");
                }
                dc->BeginDraw();
                dc->Clear(D2D1::ColorF(0, 0));
                s.renderer.Render(narrow, rect, MakeTheme(dark, HexColor(0x0078D4)));
                check(SUCCEEDED(dc->EndDraw()) && s.compositor.SaveSnapshot((output / (L"narrow-" + name)).c_str()),
                    "capture narrow recovery and long-path truncation");
            }
        }
    }
}

void CheckFailedRefreshPresentation(const std::function<void(bool, const char*)>& check,
                                    const std::filesystem::path& output) {
    using namespace pulse;
    auto owned = std::make_unique<AppState>();
    auto& s = *owned;
    s.isolatedTest = true;
    s.appPrefs.persist = s.places.persist = s.ctxMenuPrefs.persist = s.searchHistory.persist = false;
    s.shot.active = true;
    s.showDetailsPanel = false;
    s.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
        L"Failed listing refresh fixture", WS_POPUP, -30000, -30000, 1000, 720,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(s.hwnd && s.compositor.Init(s.hwnd), "failed-listing fixture initializes");
    if (!s.compositor.Dc()) {
        if (s.hwnd) DestroyWindow(s.hwnd);
        s.hwnd = nullptr;
        return;
    }
    s.renderer.SetCompositor(&s.compositor);
    EmptyStateRenderTest::SetMotion(s.renderer, false);
    s.renderer.SetDetailsPanelVisible(false);
    s.renderer.SetScale(1.0f);
    s.compositor.RecreateTextFormats(1.0f);
    s.window_tabs.NewTab(L"");
    s.pane = s.window_tabs.Active()->FocusedPane();
    auto& tab = *ActiveTab(s);
    const auto missing = output / (L"missing-" + std::to_wstring(GetCurrentProcessId()) +
        L"-" + std::to_wstring(GetTickCount64()));
    const auto address = fs::NormalizePath(missing.wstring());
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<app::WorkResult> results;
    s.worker.Start([&](app::WorkResult result) {
        std::lock_guard lock(mutex);
        results.push_back(std::move(result));
        changed.notify_all();
    });
    auto apply_result = [&](uint64_t generation) {
        std::vector<app::WorkResult> ready;
        {
            std::unique_lock lock(mutex);
            if (!changed.wait_for(lock, std::chrono::seconds(5), [&] {
                return std::any_of(results.begin(), results.end(), [&](const auto& result) {
                    return result.final && result.generation == generation;
                });
            })) return false;
            ready.swap(results);
        }
        for (auto& result : ready) ApplyWorkerResult(s, result);
        return true;
    };
    auto draw = [&](std::vector<unsigned char>& pixels, const wchar_t* filename) {
        const auto vm = BuildVm(s, false);
        const auto rect = D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()),
            static_cast<float>(s.compositor.Height()));
        const auto list = s.renderer.PaneListRect(vm.pane,
            s.renderer.ContentRect(rect.right, rect.bottom));
        const auto art = MakePaneEmptyLayout(list, 1, vm.pane.listing_failed || vm.pane.can_create).art;
        auto* dc = s.compositor.Dc();
        dc->BeginDraw();
        dc->Clear(D2D1::ColorF(0, 0));
        s.renderer.Render(vm, rect, MakeTheme(false, HexColor(0x0078D4)));
        return SUCCEEDED(dc->EndDraw()) && ReadPixels(s.compositor, art, pixels) &&
            (!filename || s.compositor.SaveSnapshot((output / filename).c_str()));
    };
    StartLoadingPath(s, tab, address);
    check(tab.loading && tab.pending_generation != 0,
        "first navigation to a missing directory retains its loading state");
    check(apply_result(tab.pending_generation) && !tab.loading && !tab.pending_generation &&
        !tab.snapshot && tab.listing_failed && !tab.banner_title.empty(),
        "real directory worker publishes the missing-path error");
    const auto failed_vm = BuildVm(s, false);
    const auto content = s.renderer.ContentRect(static_cast<float>(s.compositor.Width()),
        static_cast<float>(s.compositor.Height()));
    const auto failed_list = s.renderer.PaneListRect(failed_vm.pane, content);
    const auto up = MakeListingFailureLayout(failed_list, 1).action;
    const auto up_hit = s.renderer.HitTest(failed_vm,
        D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height())),
        (up.left + up.right) * 0.5f, (up.top + up.bottom) * 0.5f);
    check(failed_vm.pane.listing_error == fs::PathError::Missing && tab.listing_error_path == address &&
        up_hit.region == HitTestResult::PaneErrorGoUp && up_hit.pane_index == 0,
        "a real missing directory keeps its address and offers navigation to its parent");
    const auto retry = MakeListingBannerAction(failed_vm.pane, failed_list,
        content.top + s.renderer.PaneHeaderHeight(), 36, 1).bounds;
    const auto hit = s.renderer.HitTest(failed_vm,
        D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height())),
        (retry.left + retry.right) * 0.5f, (retry.top + retry.bottom) * 0.5f);
    check(failed_vm.pane.listing_failed && failed_vm.pane.banner_kind == 3 && !failed_vm.pane.can_create &&
        hit.region == HitTestResult::PaneEmptyRetry && hit.pane_index == 0,
        "a real failed listing offers retry instead of creating a folder");
    check(!s.watches.Armed(address), "missing directory has no armed filesystem watcher");
    std::vector<unsigned char> baseline, pending;
    check(draw(baseline, L"missing-settled.png"), "capture the settled error-page illustration");
    for (int retry_index = 0; retry_index < 3; ++retry_index) {
        s.last_unc_poll = GetTickCount64() - 1001;
        PollUnwatchedDirectories(s, GetTickCount64());
        check(tab.pending_generation != 0 && !tab.loading && !tab.banner_title.empty(),
            "unwatched-directory polling retries while preserving the completed error presentation");
        check(draw(pending, retry_index == 0 ? L"missing-retrying.png" : nullptr) && pending == baseline,
            "actual error-page illustration stays identical during the pending retry");
        check(apply_result(tab.pending_generation) && !tab.loading && !tab.pending_generation &&
            !tab.snapshot && !tab.banner_title.empty(),
            "a failed retry settles back to the same error page");
    }
    HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, 0,
        MAKELPARAM(static_cast<int>((retry.left + retry.right) * 0.5f),
                   static_cast<int>((retry.top + retry.bottom) * 0.5f)));
    check(tab.pending_generation != 0 && tab.loading,
        "an explicit refresh still shows loading while retrying a failed directory");
    check(apply_result(tab.pending_generation) && !tab.loading && !tab.pending_generation &&
        draw(pending, nullptr) && pending == baseline,
        "an explicit failed retry restores the completed error-page illustration");
    RefreshActiveTab(s, RefreshReason::OperationCompleted);
    check(tab.pending_generation != 0 && !tab.loading &&
        draw(pending, nullptr) && pending == baseline,
        "operation-completion refresh preserves the already completed error page");
    check(apply_result(tab.pending_generation) && !tab.loading && !tab.pending_generation,
        "operation-completion retry settles without leaving a loading state");
    check(CreateDirectoryW(missing.c_str(), nullptr) != FALSE,
        "create the previously missing directory to exercise recovery");
    const auto recovered_file = missing / L"recovered.txt";
    HANDLE file = CreateFileW(recovered_file.c_str(), GENERIC_WRITE, 0, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(file != INVALID_HANDLE_VALUE, "create a real entry for recovery verification");
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    s.last_unc_poll = GetTickCount64() - 1001;
    PollUnwatchedDirectories(s, GetTickCount64());
    check(tab.pending_generation != 0 && apply_result(tab.pending_generation) && !tab.loading &&
        tab.snapshot && tab.EntryCount() == 1 && tab.EntryAt(0).name == L"recovered.txt" &&
        !tab.listing_failed && tab.listing_error_code == ERROR_SUCCESS && tab.listing_error_path.empty() &&
        tab.banner_title.empty() && BuildVm(s, false).pane.can_create,
        "automatic polling recovers a newly available directory and clears the stale error");
    auto& layout = *s.window_tabs.Active();
    auto right = std::make_unique<app::Pane>();
    right->NewTab(address);
    right->view.SetSnapshot(tab.snapshot);
    right->view.loading = false;
    app::Pane* const left_pane = s.pane;
    app::Pane* const right_pane = right.get();
    layout.panes.push_back(std::move(right));
    layout.layout = app::LayoutPreset::TwoVertical;
    app::RebuildLayoutRoot(layout);
    tab.filter_text = L"untouched-left";
    for (const bool invalid : {false, true}) {
        FocusPane(s, left_pane);
        right_pane->view.filter_text = invalid ? L"size:invalid" : L"no-match";
        right_pane->view.scroll_y = 25;
        right_pane->view.scroll_x = 10;
        const auto filtered_vm = BuildVm(s, false);
        check(filtered_vm.pane_slots.size() == 2, "filtered fixture exposes both split panes");
        if (filtered_vm.pane_slots.size() != 2) break;
        const auto& slot = filtered_vm.pane_slots[1];
        const auto action = MakePaneEmptyLayout(s.renderer.PaneListRect(slot.pane, slot.rect), 1, true).action;
        const int x = static_cast<int>((action.left + action.right) * 0.5f);
        const int y = static_cast<int>((action.top + action.bottom) * 0.5f);
        const auto clear_hit = s.renderer.HitTest(filtered_vm,
            D2D1::RectF(0, 0, static_cast<float>(s.compositor.Width()), static_cast<float>(s.compositor.Height())),
            static_cast<float>(x), static_cast<float>(y));
        check(slot.pane.EntryCount() == 0 && slot.pane.filter_error.empty() != invalid &&
            clear_hit.region == HitTestResult::FilterClear && clear_hit.pane_index == 1,
            "valid and invalid empty filters expose clear in the owning split pane");
        HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, 0, MAKELPARAM(x, y));
        const auto cleared = BuildVm(s, false);
        check(s.pane == right_pane && right_pane->view.filter_text.empty() &&
            right_pane->view.scroll_x == 0 && right_pane->view.scroll_y == 0 &&
            cleared.pane.EntryCount() == 1 && tab.filter_text == L"untouched-left",
            "clear-filter click focuses its pane, restores entries and leaves the other filter intact");
    }
    const auto child = fs::NormalizePath((missing / L"absent-child").wstring());
    auto& target = right_pane->view;
    for (bool keyboard : {false, true}) {
        FocusPane(s, right_pane);
        NavigateTo(s, child);
        const auto failed_generation = target.pending_generation;
        check(failed_generation && apply_result(failed_generation) && target.ListingErrorKind() == fs::PathError::Missing,
            "right pane actually fails to enumerate the missing child");
        if (keyboard) {
            HandleKeyDown(&s, s.hwnd, WM_KEYDOWN, VK_RETURN, 0);
        } else {
            FocusPane(s, left_pane);
            const auto vm = BuildVm(s, false);
            if (vm.pane_slots.size() != 2) break;
            const auto& slot = vm.pane_slots[1];
            const auto action = MakeListingFailureLayout(s.renderer.PaneListRect(slot.pane, slot.rect), 1).action;
            HandleLButtonDown(&s, s.hwnd, WM_LBUTTONDOWN, 0,
                MAKELPARAM(static_cast<int>((action.left + action.right) * 0.5f),
                           static_cast<int>((action.top + action.bottom) * 0.5f)));
        }
        check(s.pane == right_pane && target.current_path == address && target.CanGoBack() &&
            target.back_stack.top().path == child && tab.filter_text == L"untouched-left",
            keyboard ? "Enter runs the same parent recovery and keeps the failed address in history" :
                       "parent click activates only the failed pane and keeps its address in history");
        const auto parent_generation = target.pending_generation;
        app::WorkResult late{};
        late.path = child;
        late.generation = failed_generation;
        late.error = true;
        late.error_code = ERROR_ACCESS_DENIED;
        ApplyWorkerResult(s, late);
        check(parent_generation && target.pending_generation == parent_generation && !target.listing_failed &&
            apply_result(parent_generation) && target.EntryCount() == 1 && !target.listing_failed,
            "late child failure cannot replace the new parent or its pending request");
        late.path = address;
        late.generation = parent_generation;
        ApplyWorkerResult(s, late);
        check(!target.listing_failed && target.EntryCount() == 1,
            "duplicate error cannot replace a completed success for the same generation");
    }
    s.worker.Stop();
    s.watches.Stop();
    check(DeleteFileW(recovered_file.c_str()) && RemoveDirectoryW(missing.c_str()),
        "isolated recovery files are removed");
    CheckListingActions(s, tab, target, check, output);
    s.renderer.SetCompositor(nullptr);
    s.compositor.Shutdown();
    DestroyWindow(s.hwnd);
    s.hwnd = nullptr;
}
}

int main(int argc, char* argv[]) {
    using namespace pulse::ui;
    const bool filter_only = argc > 1 && std::string_view(argv[1]) == "--filter-only";
    const bool recycle_only = argc > 1 && std::string_view(argv[1]) == "--recycle-only";
    const bool listing_only = argc > 1 && std::string_view(argv[1]) == "--listing-recovery";
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    OleInitialize(nullptr);
    pulse::compat::EnableDpiAwareness();
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"en-US");
    if (argc > 1 && std::string_view(argv[1]) == "--picker-art-only") {
        const int result = CheckPickerIllustrations();
        OleUninitialize();
        return result;
    }
    SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", L"1");
    const auto output = std::filesystem::absolute(L"bench_data/empty-state-render");
    std::filesystem::create_directories(output);
    int checks = 0, failures = 0;
    auto check = [&](bool ok, const char* label) {
        ++checks;
        failures += !ok;
        std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    };
    if (listing_only) {
        CheckFailedRefreshPresentation(check, output);
        SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", nullptr);
        OleUninitialize();
        std::printf("%d checks, %d failures\n", checks, failures);
        return failures ? 1 : 0;
    }
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC",
        L"Empty state frame fixture", WS_POPUP, -30000, -30000, 1000, 720,
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    {
        Compositor compositor;
        check(window && compositor.Init(window), "production compositor initializes");
        if (!compositor.Dc()) return 2;
        for (const float scale : {1.0f, 1.5f}) for (const bool dark : {false, true}) {
            compositor.RecreateTextFormats(scale);
            compositor.Resize(static_cast<int>(1000 * scale), static_cast<int>(720 * scale));
            const auto rect = D2D1::RectF(0, 0, 1000 * scale, 720 * scale);
            for (const bool motion : {false, true}) for (int scenario = 0; scenario < 8; ++scenario) {
                const bool filtered = scenario == 5 || scenario == 6;
                const bool recycle = scenario == 7;
                if (filter_only && !filtered) continue;
                if (recycle_only && scenario != 0 && !recycle) continue;
                if (scenario == 0) pulse::l10n::SetLanguage(dark ? L"zh-CN" : L"en-US");
                else if (scenario == 1) pulse::l10n::SetLanguage(L"en-US");
                // A static scene starts without outgoing commands from a previous navigation.
                MainRenderer renderer;
                renderer.SetCompositor(&compositor);
                renderer.SetDetailsPanelVisible(false);
                renderer.SetScale(scale);
                EmptyStateRenderTest::SetMotion(renderer, motion);
                WindowViewModel vm;
                vm.dark = dark;
                vm.window_title = L"Pulse";
                vm.tabs.push_back({L"Empty state", true});
                vm.pane.path = L"C:\\empty-state-fixture";
                vm.pane.header_text = L"Empty state";
                vm.pane.is_file_system = scenario <= 1 || filtered;
                vm.pane.is_recycle = recycle;
                vm.pane.can_create = scenario == 0;
                vm.pane.is_recent = scenario == 2;
                vm.pane.is_starred = scenario == 3;
                if (scenario == 1) {
                    vm.pane.listing_failed = true;
                    vm.pane.banner_kind = 3;
                    vm.pane.banner_title = L"Cannot open";
                    vm.pane.banner_message = L"The system cannot find the path specified.";
                }
                if (filtered) vm.pane.filter_text = scenario == 5 ? L"no-match" : L"size:invalid";
                if (scenario == 6) vm.pane.filter_error = L"Invalid filter: size:invalid";
                const auto list = renderer.PaneListRect(vm.pane,
                    renderer.ContentRect(rect.right, rect.bottom));
                const auto folder_layout = MakeEmptyFolderLayout(list, scale, vm.pane.can_create && !recycle);
                if (scenario == 0 || recycle)
                    check(!folder_layout.show_message && (!folder_layout.show_action ||
                        folder_layout.action.top == folder_layout.title.bottom + 14 * scale),
                        "empty folders and recycle bin reserve no caption space");
                const auto art = scenario == 0 || recycle ? folder_layout.art :
                    MakePaneEmptyLayout(list, scale, vm.pane.can_create ||
                    vm.pane.listing_failed || !vm.pane.filter_text.empty(),
                    scenario == 4 ? 320.0f / 240.0f : 512.0f / 360.0f).art;
                if (scenario <= 1 || filtered) {
                    const auto action = scenario == 0 ? MakeEmptyFolderLayout(list, scale, true).action :
                        MakePaneEmptyLayout(list, scale, true).action;
                    if (scenario == 0) {
                        const float divider = action.right - fluent::SplitButtonSpec::MenuWidthDip * scale;
                        const float y = (action.top + action.bottom) * 0.5f;
                        const auto primary = renderer.HitTest(vm, rect, divider - 1, y);
                        const auto menu = renderer.HitTest(vm, rect, divider, y);
                        check(primary.region == HitTestResult::PaneEmptyNewFolder &&
                            menu.region == HitTestResult::PaneEmptyNewMenu && menu.pane_index == 0 &&
                            menu.control_bounds.left == action.left && menu.control_bounds.bottom == action.bottom &&
                            renderer.HitTest(vm, rect, action.right + 1, y).region != HitTestResult::PaneEmptyNewMenu,
                            "empty folder split uses the painted divider and anchors to the complete button");
                        const auto narrow = MakeEmptyFolderLayout(D2D1::RectF(0, 0, 180 * scale, 320 * scale), scale, true);
                        check(narrow.show_action && narrow.action.left > 0 && narrow.action.right < 180 * scale &&
                            !MakeEmptyFolderLayout(list, scale, false).show_action,
                            "split fits the narrowest actionable pane and stays hidden for read-only folders");
                        if (motion) {
                            vm.hover_region = HitTestResult::PaneEmptyNewMenu;
                            vm.hover_control_index = 0;
                        }
                    }
                    const auto hit = renderer.HitTest(vm, rect,
                        (action.left + action.right) * 0.5f, (action.top + action.bottom) * 0.5f);
                    check(hit.region == (scenario == 0 ? HitTestResult::PaneEmptyNewFolder :
                        scenario == 1 ? HitTestResult::PaneEmptyRetry : HitTestResult::FilterClear) &&
                        hit.pane_index == 0 && std::abs(action.bottom - action.top - 32 * scale) < 0.01f,
                        "empty-state action has the expected operation and 32 DIP height");
                }
                std::vector<unsigned char> baseline, pixels;
                int changed_frames = 0, draw_failures = 0;
                size_t max_changed_bytes = 0;
                for (int frame = 0; frame < 32; ++frame) {
                    auto* dc = compositor.Dc();
                    dc->BeginDraw();
                    dc->Clear(D2D1::ColorF(0, 0));
                    renderer.Render(vm, rect, MakeTheme(dark, HexColor(0x0078D4)));
                    if (FAILED(dc->EndDraw()) || !ReadPixels(compositor, art, pixels)) {
                        ++draw_failures;
                    } else if (frame == 0) {
                        baseline = pixels;
                    } else {
                        size_t changed = 0;
                        for (size_t i = 0; i < pixels.size() && i < baseline.size(); ++i)
                            changed += pixels[i] != baseline[i];
                        changed_frames += changed != 0;
                        max_changed_bytes = std::max(max_changed_bytes, changed);
                    }
                    if (frame == 0 || frame == 31) {
                        const auto name = std::to_wstring(scenario) + (motion ? L"-motion" : L"-static") + (dark ? L"-dark-" : L"-light-") +
                            std::to_wstring(static_cast<int>(scale * 100)) + L"-" +
                            std::to_wstring(frame) + L".png";
                        if (!compositor.SaveSnapshot((output / name).c_str())) ++draw_failures;
                    }
                    compositor.Present();
                }
                std::printf("[FRAMES] scenario=%d motion=%d dark=%d scale=%.1f changed=%d max_changed_bytes=%zu\n",
                    scenario, motion, dark, scale, changed_frames, max_changed_bytes);
                size_t visible_pixels = 0;
                for (size_t i = 4; i + 3 < baseline.size(); i += 4)
                    visible_pixels += baseline[i] != baseline[0] || baseline[i + 1] != baseline[1] ||
                                      baseline[i + 2] != baseline[2];
                check(visible_pixels > baseline.size() / 80,
                    "illustration contains visible pixels rather than a stable blank region");
                check(draw_failures == 0, "32 consecutive frames render and read back successfully");
                check(changed_frames == 0, "static empty-state pixels remain identical across presented frames");
                if (recycle && !IsHighContrast()) {
                    size_t blue_pixels = 0;
                    for (size_t i = 0; i + 3 < baseline.size(); i += 4)
                        blue_pixels += baseline[i] >= baseline[i + 2] + 18;
                    check(blue_pixels > baseline.size() / 80,
                        "empty recycle bin visibly renders its blue-gray illustration");
                }
                if (filtered) {
                    check(EmptyStateRenderTest::FilterArtLoaded(renderer, scenario == 6),
                        "filter empty state draws the embedded illustration rather than a fallback glyph");
                    const auto& label = pulse::l10n::Get(pulse::l10n::StringId::ClearFilter);
                    const auto action = MakePaneEmptyLayout(list, scale, true).action;
                    check(!label.empty(), "clear-filter action has a localized label");
                    check(EmptyStateRenderTest::MeasureButtonWidth(renderer, label) <= action.right - action.left,
                        "clear-filter label and padding fit inside the action button");
                }
                renderer.SetCompositor(nullptr);
            }
        }
    }
    DestroyWindow(window);
    if (!filter_only && !recycle_only) CheckFailedRefreshPresentation(check, output);
    SetEnvironmentVariableW(L"PULSE_TEST_HIDDEN_SHOT", nullptr);
    OleUninitialize();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
