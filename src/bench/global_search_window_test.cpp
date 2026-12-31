// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include <windows.h>
#include <memory>
#include <string>
#include <string_view>
#include "../app/global_search_window.h"
#include "../ui/quick_preview_window.h"
#include "../ui/lumatext_renderer.h"
#include "../app/global_search_window.cpp"
#include "content_search_fixture.h"
#include <wincodec.h>
#include <iostream>
#include <filesystem>
#include <fstream>

namespace pulse {
struct GlobalSearchWindowTestPeer {
    using State = GlobalSearchWindow::Impl;
    static State& Get(GlobalSearchWindow& window) { return *window.impl_; }
    static bool BindDatabase(GlobalSearchWindow& window, const std::wstring& database_path) {
        if (!window.impl_) window.impl_ = std::make_unique<State>();
        return window.impl_->contents.SetDatabasePathForTesting(database_path);
    }
};
}

namespace pulse::ui {
struct ThumbnailCacheTestAccess {
    static void SeedText(ThumbnailCache& cache, const std::wstring& path, uint32_t pixels, const std::wstring& text) {
        std::lock_guard lock(cache.mutex_);
        const auto key = cache.Key(path, pixels, 0, 0);
        if (cache.items_.contains(key)) return;
        ThumbnailCache::Item item;
        item.kind = ipc::PreviewContentKind::Text;
        item.text = text;
        item.bytes_read = static_cast<uint32_t>(text.size() * sizeof(wchar_t));
        cache.lru_.push_front(key);
        item.lru_position = cache.lru_.begin();
        cache.items_.insert_or_assign(key, std::move(item));
    }
};
struct QuickPreviewAppearanceProbe {
    static bool HeaderPixelMatches(const std::filesystem::path& path, bool dark) {
        ComPtr<IWICImagingFactory> factory;
        ComPtr<IWICBitmapDecoder> decoder;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> pixels;
        HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(&factory));
        if (SUCCEEDED(result)) result = factory->CreateDecoderFromFilename(path.c_str(), nullptr,
            GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder);
        if (SUCCEEDED(result)) result = decoder->GetFrame(0, &frame);
        if (SUCCEEDED(result)) result = factory->CreateFormatConverter(&pixels);
        if (SUCCEEDED(result)) result = pixels->Initialize(frame.get(), GUID_WICPixelFormat32bppBGRA,
            WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom);
        BYTE pixel[4]{};
        const WICRect point{5, 5, 1, 1};
        if (SUCCEEDED(result)) result = pixels->CopyPixels(&point, 4, 4, pixel);
        const BYTE expected = dark ? 0x15 : 0xf7;
        const bool matches = SUCCEEDED(result) && pixel[0] == expected && pixel[1] == expected &&
            pixel[2] == expected && pixel[3] == 255;
        if (!matches) std::cout << "[INFO] preview header " << (dark ? "dark" : "light") <<
            " actual BGRA=" << static_cast<int>(pixel[0]) << ',' << static_cast<int>(pixel[1]) << ',' <<
            static_cast<int>(pixel[2]) << ',' << static_cast<int>(pixel[3]) << " expected gray=" <<
            static_cast<int>(expected) << " HRESULT=" << std::hex << result << std::dec << '\n';
        if (!matches) return false;
        UINT width = 0, height = 0;
        if (FAILED(frame->GetSize(&width, &height)) || width < 6 || height < 20) return false;
        const WICRect footer_band{static_cast<INT>(width / 3), static_cast<INT>(height - 18),
            static_cast<INT>(width / 3), 16};
        const UINT stride = static_cast<UINT>(footer_band.Width) * 4;
        std::vector<BYTE> band(static_cast<size_t>(stride) * footer_band.Height);
        if (FAILED(pixels->CopyPixels(&footer_band, stride, static_cast<UINT>(band.size()), band.data()))) return false;
        for (size_t i = 0; i < band.size(); i += 4) {
            if (band[i] != expected || band[i + 1] != expected || band[i + 2] != expected || band[i + 3] != 255) {
                std::cout << "[INFO] preview text reaches reserved footer band in " << (dark ? "dark" : "light") << " snapshot\n";
                return false;
            }
        }
        return true;
    }
    static bool Snapshot(QuickPreviewWindow& window, const std::filesystem::path& folder, bool dark) {
        window.safe_mode_ = true;
        window.item_.path = (folder / L"appearance-preview.txt").wstring();
        window.item_.name = L"appearance-preview.txt";
        SetWindowPos(window.hwnd_, nullptr, 0, 0, 720, 480, SWP_NOMOVE | SWP_NOZORDER);
        window.Resize();
        RECT client{};
        GetClientRect(window.hwnd_, &client);
        if (window.compositor_.Width() != client.right || window.compositor_.Height() != client.bottom) {
            std::cout << "[INFO] preview viewport HWND=" << client.right << 'x' << client.bottom <<
                " compositor=" << window.compositor_.Width() << 'x' << window.compositor_.Height() << '\n';
            return false;
        }
        std::wstring text = L"Pulse quick preview\r\n\r\n";
        text += L"Theme changes preserve the open file, scroll position and selection.\r\n";
        text += L"浅色与深色预览使用同一份文本内容。\r\n\r\n";
        for (int i = 1; i <= 50; ++i)
            text += L"Line " + std::to_wstring(i) + L": retained preview content and readable controls.\r\n";
        ThumbnailCacheTestAccess::SeedText(*window.thumbnails_, window.item_.path,
            window.RequestedPixelSize(window.ContentRect()), text);
        window.SetAppearance(dark, WindowEffect::None, HexColor(0x8040b0));
        window.text_scroll_ = 0;
        window.sel_anchor_ = window.sel_focus_ = 0;
        ShowWindow(window.hwnd_, SW_SHOW);
        const auto path = folder / (dark ? L"quick-preview-dark.png" : L"quick-preview-light.png");
        return window.Render(path.c_str()) && window.native_kind_ == QuickPreviewWindow::NativeKind::Text &&
            window.preview_text_ == text && HeaderPixelMatches(path, dark);
    }
    static bool TextEndVisible(QuickPreviewWindow& window) {
        if (!window.text_layout_.get()) return false;
        window.ResetTextScroll();
        window.text_scroll_ = window.TextScrollMaximum();
        const auto viewport = window.TextViewport();
        FLOAT x = 0, y = 0;
        DWRITE_HIT_TEST_METRICS metrics{};
        const auto end = static_cast<uint32_t>(window.preview_text_.size() - 3);
        const HRESULT result = window.text_layout_->HitTestTextPosition(end, FALSE, &x, &y, &metrics);
        uint32_t index = 0;
        return SUCCEEDED(result) && y >= window.text_scroll_ - 0.5f &&
            y + metrics.height - window.text_scroll_ <= viewport.bottom - viewport.top + 0.5f &&
            !window.HitTestText(viewport.left + 10, viewport.bottom + 4, index);
    }
    static bool Check(QuickPreviewWindow& window) {
        window.preview_text_ = L"Retained preview content";
        window.text_scroll_ = 123.0f;
        window.sel_anchor_ = 2;
        window.sel_focus_ = 9;
        window.find_query_ = L"preview";
        const auto generation = window.generation_;
        const auto accent = HexColor(0x8040b0);
        window.SetAppearance(true, WindowEffect::Acrylic, accent);
        SendMessageW(window.hwnd_, WM_THEMECHANGED, 0, 0);
        return window.dark_ && window.effect_ == WindowEffect::Acrylic && window.accent_.r == accent.r &&
            window.generation_ == generation && window.text_scroll_ == 123.0f &&
            window.preview_text_ == L"Retained preview content" && window.sel_anchor_ == 2 &&
            window.sel_focus_ == 9 && window.find_query_ == L"preview";
    }
};
}

namespace pulse::index {
struct ContentRefreshTestPeer {
    static void SetGeneration(ContentSearchClient& client, uint64_t generation) {
        client.generation_.store(generation);
    }
    static void Queue(ContentSearchClient& client, ContentSearchUpdate update) {
        std::lock_guard lock(client.updates_mu_);
        client.updates_.push_back(std::move(update));
    }
};
}

namespace {
void Pump(DWORD milliseconds) {
    const auto end = GetTickCount64() + milliseconds;
    do {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); }
        Sleep(10);
    } while (GetTickCount64() < end);
}
bool RowPixelMatches(pulse::GlobalSearchWindowTestPeer::State& state, int row, UINT x, float offset, D2D1_COLOR_F color) {
    state.selected = row;
    // FLIP_DISCARD makes the target undefined after Present; sample the completed frame first.
    state.Paint(false);
    auto* dc = state.compositor.Dc();
    if (!dc) return false;
    Microsoft::WRL::ComPtr<ID2D1Image> source;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> bitmap, sample;
    dc->GetTarget(&source);
    HRESULT result = source.As(&bitmap);
    const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (SUCCEEDED(result)) result = dc->CreateBitmap(D2D1::SizeU(1, 1), nullptr, 0, properties, &sample);
    const UINT sample_x = static_cast<UINT>(state.Px(static_cast<float>(x)));
    const UINT y = static_cast<UINT>(state.Px(state.ResultLayout().ItemRect(row).top + offset));
    const D2D1_RECT_U area{sample_x, y, sample_x + 1, y + 1};
    if (SUCCEEDED(result)) result = sample->CopyFromBitmap(nullptr, bitmap.Get(), &area);
    D2D1_MAPPED_RECT pixel{};
    if (SUCCEEDED(result)) result = sample->Map(D2D1_MAP_OPTIONS_READ, &pixel);
    if (FAILED(result)) {
        std::cout << "[INFO] row pixel sampling HRESULT=" << std::hex << result << std::dec << '\n';
        return false;
    }
    const auto accent = color;
    const bool matches = std::abs(static_cast<int>(pixel.bits[0]) - static_cast<int>(std::lround(accent.b * 255))) <= 5 &&
        std::abs(static_cast<int>(pixel.bits[1]) - static_cast<int>(std::lround(accent.g * 255))) <= 5 &&
        std::abs(static_cast<int>(pixel.bits[2]) - static_cast<int>(std::lround(accent.r * 255))) <= 5;
    if (!matches) std::cout << "[INFO] selected row pixel (" << sample_x << ',' << y << ") actual BGRA=" <<
        static_cast<int>(pixel.bits[0]) << ',' << static_cast<int>(pixel.bits[1]) << ',' <<
        static_cast<int>(pixel.bits[2]) << ',' << static_cast<int>(pixel.bits[3]) << " expected RGB=" <<
        std::lround(accent.r * 255) << ',' << std::lround(accent.g * 255) << ',' << std::lround(accent.b * 255) << '\n';
    sample->Unmap();
    return matches;
}
bool SelectionMarkerMatches(pulse::GlobalSearchWindowTestPeer::State& state, int row) {
    return RowPixelMatches(state, row, 6, 14, state.Theme().accent);
}
bool Capture(pulse::GlobalSearchWindowTestPeer::State& state, const std::wstring& path) {
    Pump(30);
    const UINT width = static_cast<UINT>(state.Px(state.width)), height = static_cast<UINT>(state.Px(state.height));
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
    Microsoft::WRL::ComPtr<IWICBitmap> image;
    Microsoft::WRL::ComPtr<IWICStream> stream;
    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_factory;
    HRESULT result = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(result)) result = factory->CreateBitmap(width, height, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &image);
    state.EnsureTarget();
    const auto live_target = state.target;
    const auto live_brush = state.brush;
    state.target.Reset(); state.brush.Reset();
    auto properties = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE);
    properties.dpiX = properties.dpiY = 96 * state.scale;
    if (SUCCEEDED(result)) result = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_factory.GetAddressOf());
    if (SUCCEEDED(result)) result = d2d_factory->CreateWicBitmapRenderTarget(image.Get(), properties, &state.target);
    if (SUCCEEDED(result)) result = state.target->CreateSolidColorBrush(D2D1::ColorF(0xffffff), &state.brush);
    if (SUCCEEDED(result)) {
        state.Paint();
        RECT edit_rect{}; GetClientRect(state.edit, &edit_rect);
        BITMAPINFO info{}; info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth = edit_rect.right; info.bmiHeader.biHeight = -edit_rect.bottom;
        info.bmiHeader.biPlanes = 1; info.bmiHeader.biBitCount = 32;
        void* pixels = nullptr;
        HDC memory = CreateCompatibleDC(nullptr);
        HBITMAP bitmap = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
        const auto old = SelectObject(memory, bitmap);
        FillRect(memory, &edit_rect, state.background);
        if (!state.compositor.PaintLumaEdit(state.edit, memory, state.edit_format.Get(), state.Theme().text, state.EditBackground()))
            SendMessageW(state.edit, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(memory), PRF_CLIENT | PRF_ERASEBKGND);
        if (state.EditBackground().a == 0 && static_cast<const BYTE*>(pixels)[
            (static_cast<size_t>(edit_rect.bottom / 2) * edit_rect.right + edit_rect.right - 2) * 4 + 3] != 0) {
            std::cout << "[FAIL] Search edit background is not transparent\n";
            result = E_FAIL;
        }
        SelectObject(memory, old);
        Microsoft::WRL::ComPtr<IWICBitmap> edit_image;
        Microsoft::WRL::ComPtr<ID2D1Bitmap> edit_bitmap;
        if (SUCCEEDED(factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapUsePremultipliedAlpha, &edit_image)) &&
            SUCCEEDED(state.target->CreateBitmapFromWicBitmap(edit_image.Get(), nullptr, &edit_bitmap))) {
            state.target->BeginDraw();
            state.target->DrawBitmap(edit_bitmap.Get(), {116, 23, state.width - 72, 58});
            const HRESULT painted_edit = state.target->EndDraw();
            if (SUCCEEDED(result)) result = painted_edit;
        }
        DeleteObject(bitmap); DeleteDC(memory);
    }
    state.target = live_target; state.brush = live_brush;
    if (SUCCEEDED(result)) result = factory->CreateStream(&stream);
    if (SUCCEEDED(result)) result = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(result)) result = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(result)) result = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(result)) result = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(result)) result = frame->Initialize(nullptr);
    if (SUCCEEDED(result)) result = frame->SetSize(width, height);
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGR;
    if (SUCCEEDED(result)) result = frame->SetPixelFormat(&format);
    if (SUCCEEDED(result)) result = frame->WriteSource(image.Get(), nullptr);
    if (SUCCEEDED(result)) result = frame->Commit();
    if (SUCCEEDED(result)) result = encoder->Commit();
    if (FAILED(result)) std::cout << "Capture failure HRESULT=0x" << std::hex << static_cast<unsigned long>(result) << std::dec << '\n';
    return SUCCEEDED(result);
}
}
int wmain(int argc, wchar_t** argv) {
    using SetAwareness = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    const auto set_awareness = reinterpret_cast<SetAwareness>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
    if (set_awareness) set_awareness(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    const bool routing_only = (argc > 1 && std::wstring_view(argv[1]) == L"--routing-only") ||
        (argc > 2 && std::wstring_view(argv[2]) == L"--routing-only");
    const bool appearance_only = argc > 1 && std::wstring_view(argv[1]) == L"--appearance-keyboard";
    const bool smooth_only = argc > 1 && std::wstring_view(argv[1]) == L"--smooth-scroll";
    const bool text_render_only = argc > 1 && std::wstring_view(argv[1]) == L"--text-render-only";
    const bool storage_isolation_only = argc > 1 && std::wstring_view(argv[1]) == L"--storage-isolation-only";
    const bool mouse_only = argc > 1 && std::wstring_view(argv[1]) == L"--mouse-hit-test";
    const bool order_only = argc > 1 && std::wstring_view(argv[1]) == L"--result-order";
    const bool idle_only = argc > 1 && std::wstring_view(argv[1]) == L"--idle-graphics";
    std::filesystem::path output = argc > 1 && std::wstring_view(argv[1]) != L"--routing-only" && !smooth_only && !storage_isolation_only && !appearance_only && !text_render_only && !mouse_only && !order_only && !idle_only
        ? argv[1] : L"bench_data/global-search-window";
    int failed = 0;
    const auto check = [&](bool ok, const char* label) { std::cout << (ok ? "[PASS] " : "[FAIL] ") << label << '\n'; if (!ok) ++failed; };
    if (order_only) {
        using namespace pulse::global_search;
        using State = pulse::GlobalSearchWindowTestPeer::State;
        using Focus = State::Focus;
        pulse::GlobalSearchWindow window;
        window.SetAppearance(false, pulse::ui::WindowEffect::None, L"", D2D1::ColorF(0x0078d4));
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
        WNDCLASSW cls{};
        cls.lpfnWndProc = State::WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"Pulse.GlobalSearch.OrderFixture";
        RegisterClassW(&cls);
        state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, cls.lpszClassName, L"",
            WS_POPUP | WS_CLIPCHILDREN, 100, 100, 380, 488, nullptr, nullptr, cls.hInstance, &state);
        state.edit = pulse::ui::CreateChildEdit(state.hwnd);
        check(state.hwnd && state.edit, "create narrow production search controls");
        if (state.hwnd && state.edit) {
            ShowWindow(state.hwnd, SW_SHOW);
            state.Layout();
            using Action = pulse::GlobalSearchWindow::ResultAction;
            std::wstring copied;
            int unexpected = 0;
            window.SetResultCallback([&](const std::wstring& path, Action action) {
                if (action == Action::CopyPath) copied = path;
                else ++unexpected;
            });
            state.rows = {{L"a.txt", L"C:\\a.txt", {}, false}, {L"b.txt", L"C:\\b.txt", {}, false}};
            POINT hit{state.Px(64), state.Px(pulse::kResultsTop + pulse::kRow + 12)};
            ClientToScreen(state.hwnd, &hit);
            for (int i = 0; i < 2; ++i) PostMessageW(state.hwnd, WM_KEYDOWN, VK_DOWN, 0);
            PostMessageW(state.hwnd, WM_KEYDOWN, VK_RETURN, 0);
            SendMessageW(state.hwnd, WM_CONTEXTMENU, reinterpret_cast<WPARAM>(state.hwnd), MAKELPARAM(hit.x, hit.y));
            check(copied == L"C:\\b.txt" && state.selected == 1 && window.Visible(),
                "context menu copies the hit path and keeps search visible");
            const auto tab = state.ControlBounds(Focus::Content);
            const auto point = MAKELPARAM(state.Px((tab.left + tab.right) / 2), state.Px((tab.top + tab.bottom) / 2));
            SendMessageW(state.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, point);
            SendMessageW(state.hwnd, WM_LBUTTONUP, 0, MAKELPARAM(8, 250));
            check(!state.content_mode && state.focus == Focus::Content, "dragging off a tab cancels activation");
            state.Key(VK_RETURN);
            check(state.content_mode && !unexpected && window.Visible(), "Enter changes mode without opening a file");
            state.FocusControl(Focus::Name);
            state.Key(VK_RETURN);
            state.current_folder = L"C:\\Example";
            for (auto scope : {Focus::Current, Focus::Everywhere}) {
                const auto bounds = state.ControlBounds(scope);
                const auto pos = MAKELPARAM(state.Px((bounds.left + bounds.right) / 2), state.Px((bounds.top + bounds.bottom) / 2));
                SendMessageW(state.hwnd, WM_LBUTTONDOWN, MK_LBUTTON, pos);
                check(state.current_only != (scope == Focus::Current), "scope waits for release");
                SendMessageW(state.hwnd, WM_LBUTTONUP, 0, pos);
                check(state.current_only == (scope == Focus::Current), "matching release switches scope");
            }
            state.current_folder.clear();
            window.SetResultCallback({});
            const auto filetime = [](WORD day) {
                const SYSTEMTIME time{2026, 11, 0, day, 12, 0, 0, 0};
                SYSTEMTIME utc{};
                FILETIME ft{};
                TzSpecificLocalTimeToSystemTime(nullptr, &time, &utc);
                SystemTimeToFileTime(&utc, &ft);
                return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
            };
            state.local_ready = state.network_ready = true;
            state.local_result.hits = {
                {L"C:\\Example\\item10.TXT", L"item10.TXT", false, 300, filetime(25)},
                {L"C:\\Example\\item2.txt", L"item2.txt", false, 0, filetime(27)},
                {L"C:\\other\\archive.zip", L"archive.zip", false, 900, filetime(25)},
                {L"C:\\OTHER\\a.folder", L"a.folder", true, 0, 0},
            };
            state.local_result.total = state.local_result.hits.size();
            state.MergeFilenames();
            state.motion_override = 0;
            state.FocusControl(Focus::Sort);
            PostMessageW(state.hwnd, WM_KEYDOWN, VK_DOWN, 0);
            PostMessageW(state.hwnd, WM_KEYDOWN, VK_RETURN, 0);
            state.Key(VK_RETURN);
            check(state.sort == Sort::Name && state.rows[2].name == L"item2.txt" && state.rows[3].name == L"item10.TXT",
                "keyboard dropdown applies natural filename sorting");
            check(state.rows[static_cast<size_t>(state.selected)].name == L"item10.TXT",
                "changing sort preserves selected file");

            state.network_result.hits = {{L"C:\\Other\\0.pdf", L"0.pdf", false, 500, filetime(27)}};
            state.network_result.total = state.network_result.hits.size();
            state.MergeFilenames();
            check(state.rows.front().name == L"0.pdf" && state.rows[static_cast<size_t>(state.selected)].name == L"item10.TXT",
                "a late provider result is sorted without changing selected file");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Size) + 1);
            check(state.rows.front().name == L"item2.txt" && state.rows.back().directory,
                "size sort recognizes zero-byte files and keeps folders after files");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Type) + 3);
            check(state.rows.front().name == L"archive.zip" && state.rows.back().directory,
                "descending size sort keeps unavailable folder sizes last");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Modified) + 1);
            check(state.rows.front().name == L"item2.txt" && state.rows.back().modified == 0,
                "modified sort uses provider timestamps and keeps missing timestamps last");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Type) + 1);
            check(state.rows.front().directory && state.rows[1].name == L"archive.zip",
                "type sorting handles folders separately from filename extensions");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Type) + 2);
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Path) + 1);
            check(state.rows.front().name == L"item2.txt" && state.rows[1].name == L"item10.TXT",
                "path sort groups nearby names in natural order");
            state.ApplyOrderCommand(Focus::Sort, static_cast<int>(Sort::Relevance) + 1);
            check(state.rows.front().name == L"item10.TXT" && state.rows.back().name == L"0.pdf",
                "relevance restores provider order");

            const auto group_button = state.ControlBounds(Focus::Group);
            const auto sort_button = state.ControlBounds(Focus::Sort);
            check(sort_button.left >= 0 && sort_button.right < group_button.left &&
                group_button.right < state.width && group_button.bottom < pulse::kResultsTop,
                "narrow layout fits both dropdowns above the result viewport");
            const auto group_click = MAKELPARAM(state.Px((group_button.left + group_button.right) / 2),
                state.Px((group_button.top + group_button.bottom) / 2));
            SendMessageW(state.hwnd, WM_LBUTTONDOWN, 0, group_click);
            PostMessageW(state.hwnd, WM_KEYDOWN, VK_DOWN, 0);
            PostMessageW(state.hwnd, WM_KEYDOWN, VK_RETURN, 0);
            SendMessageW(state.hwnd, WM_LBUTTONUP, 0, group_click);
            check(state.group == Group::Type && state.groups.size() == 4 &&
                std::any_of(state.groups.begin(), state.groups.end(), [](const auto& group) {
                    return group.label == L".txt" && group.count == 2;
                }), "mouse opens Group and file types group case-insensitively");
            state.scroll_y = 0;
            check(state.ResultRowAt(80, pulse::kResultsTop + 5) == -1 &&
                state.ResultRowAt(80, state.ResultLayout().ItemRect(0).top + 3) == 0,
                "group heading is excluded from hit testing while its first result remains clickable");
            state.ApplyOrderCommand(Focus::Group, static_cast<int>(Group::Location) + 1);
            check(state.groups.size() == 2 && state.groups.back().count == 3,
                "locations group case-insensitively by parent folder");
            state.ApplyOrderCommand(Focus::Group, static_cast<int>(Group::Modified) + 1);
            check(state.groups.size() == 3 && state.groups[0].label == L"2026-11-27" &&
                state.groups[1].label == L"2026-11-25" && state.groups[2].count == 1,
                "modified date uses descending local calendar days with unavailable metadata last");

            state.FocusControl(Focus::Results);
            state.Key(VK_END);
            check(state.selected == static_cast<int>(state.rows.size()) - 1 && state.scroll_y == state.MaxScroll(),
                "End reveals the last result with group header height in the scroll range");
            state.Key(VK_HOME);
            check(state.selected == 0 && state.scroll_y == 0, "Home restores the first heading and result");
            state.Key(VK_NEXT);
            check(state.selected > 0 && state.ResultLayout().ItemRect(state.selected).bottom <= state.height - 48,
                "page navigation skips group headers and reveals a selectable result");
            state.Key(VK_HOME);
            state.motion_override = 1;
            state.Key(VK_END);
            state.TickMotion(pulse::ui::AnimationTimeMs() + 80);
            check(state.scroll_y > 0 && state.scroll_y < state.MaxScroll() && state.scroll_motion.Pending(),
                "keyboard reveal moves through a visible intermediate scroll position");
            state.Key(VK_HOME);
            state.TickMotion(pulse::ui::AnimationTimeMs() + 1000);
            check(state.scroll_y == 0 && state.selected == 0 && !state.scroll_motion.Pending(),
                "reversing keyboard reveal settles at the first grouped result and releases scheduled scrolling");
            state.motion_override = 0;

            state.content_mode = true;
            state.rows.clear(); state.groups.clear(); state.selected = 0; state.scroll_y = 0;
            state.generation = 1;
            pulse::index::ContentRefreshTestPeer::SetGeneration(state.contents, state.generation);
            const auto send_hit = [&](uint32_t line, uint64_t modified) {
                pulse::index::ContentSearchUpdate update;
                update.progress.generation = state.generation;
                pulse::index::ContentHit hit;
                hit.path = L"C:\\Example\\line.txt";
                hit.name = L"line.txt";
                hit.line = line;
                hit.modified = modified;
                update.hits.push_back(std::move(hit));
                pulse::index::ContentRefreshTestPeer::Queue(state.contents, std::move(update));
                SendMessageW(state.hwnd, pulse::kContentResult, 0, 0);
            };
            send_hit(2, filetime(25));
            send_hit(1, filetime(27));
            check(state.rows.size() == 2 && state.rows.front().line == 1 && state.rows[static_cast<size_t>(state.selected)].line == 2,
                "streamed content retains the selected line in a file with more than one hit");
            output /= L"result-order";
            std::filesystem::create_directories(output);
            state.Paint(false);
            check(state.compositor.SaveSnapshot((output / L"groups-narrow.png").c_str()),
                "capture grouped narrow search window using the production compositor");

            state.motion_override = 1;
            state.content_mode = false;
            state.rows = {{L"first.txt", L"C:\\Example\\first.txt"},
                {L"second.txt", L"C:\\Example\\second.txt", {}, false, 0, 0, 0, 1}};
            state.groups.clear(); state.group = Group::None; state.selected = 0; state.scroll_y = 0;
            const auto first_top = state.ResultLayout().ItemRect(0).top;
            const auto start = pulse::ui::AnimationTimeMs();
            state.ApplyOrderCommand(Focus::Group, static_cast<int>(Group::Location) + 1, start);
            const float final_top = state.ResultLayout().ItemRect(0).top;
            const auto visual_top = [&] {
                const auto slot = std::find_if(state.result_slots.begin(), state.result_slots.end(),
                    [](const auto& item) { return item.source == 0; });
                return slot == state.result_slots.end() ? state.ResultLayout().ItemRect(0).top : state.ResultVisual(*slot).bounds.top;
            };
            state.TickMotion(start + 80);
            const float middle = visual_top();
            check(state.result_reflow.Pending() && first_top < middle && middle < final_top &&
                state.ResultRowAt(80, middle - 1) == -1 && state.ResultRowAt(80, middle + 3) == 0 &&
                std::abs(state.ResultBounds(0).top - middle) < 0.1f,
                "grouping shares current geometry with mouse hits and keyboard context menu");
            check(RowPixelMatches(state, 0, 6, middle - final_top + 14, state.Theme().accent),
                "the selected marker paints at the same intermediate row position");
            state.ApplyOrderCommand(Focus::Group, static_cast<int>(Group::None) + 1, start + 80);
            check(state.result_reflow.Pending() && std::abs(visual_top() - middle) < 0.1f,
                "reversing grouping retargets from the displayed position");
            state.TickMotion(start + 500);
            check(!state.result_reflow.Pending() && visual_top() == first_top && !KillTimer(state.hwnd, pulse::kScrollTimer),
                "group reflow finishes at the target and releases scheduling");
        }
        window.Shutdown();
        CoUninitialize();
        return failed ? 1 : 0;
    }
    if (mouse_only) {
        pulse::GlobalSearchWindow window;
        window.SetAppearance(false, pulse::ui::WindowEffect::None, L"", D2D1::ColorF(0x0078d4));
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
        WNDCLASSW cls{};
        cls.lpfnWndProc = pulse::GlobalSearchWindowTestPeer::State::WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"Pulse.GlobalSearch.MouseFixture";
        RegisterClassW(&cls);
        state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, cls.lpszClassName, L"", WS_POPUP,
            -30000, -30000, 780, 488, nullptr, nullptr, cls.hInstance, &state);
        check(state.hwnd != nullptr, "create mouse fixture without starting search workers");
        if (state.hwnd) {
            int opened = 0;
            std::wstring opened_path;
            window.SetResultCallback([&](const std::wstring& path, pulse::GlobalSearchWindow::ResultAction action) {
                if (action == pulse::GlobalSearchWindow::ResultAction::Open) { ++opened; opened_path = path; }
            });
            for (float scale : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f}) {
                state.scale = scale;
                state.rows = {{L"first.txt", L"C:\\fixture\\first.txt", {}, false},
                    {L"last.txt", L"C:\\fixture\\last.txt", {}, false}};
                state.selected = 0;
                ShowWindow(state.hwnd, SW_SHOWNOACTIVATE);
                const auto click = [&](UINT message, float x, float y) {
                    SendMessageW(state.hwnd, message, 0, MAKELPARAM(state.Px(x), state.Px(y)));
                };
                // Include the exact end of the last row and both horizontal client edges.
                const LONG row_end = static_cast<LONG>(pulse::kResultsTop + 2 * pulse::kRow);
                const float last_row = pulse::kResultsTop + pulse::kRow + 26;
                for (const POINT point : {POINT{80, row_end}, POINT{80, 400}, POINT{-1, 250},
                        POINT{780, 250}, POINT{80, 440}}) {
                    const int before = opened;
                    click(WM_LBUTTONDOWN, static_cast<float>(point.x), static_cast<float>(point.y));
                    click(WM_LBUTTONDBLCLK, static_cast<float>(point.x), static_cast<float>(point.y));
                    check(state.selected == 0 && opened == before && window.Visible(),
                        "blank or outside clicks preserve selection and keep search open");
                }
                click(WM_LBUTTONDOWN, 80, last_row);
                check(state.selected == 1, "click selects an existing result at each DPI");
                state.selected = 0;
                const int before = opened;
                click(WM_LBUTTONDBLCLK, 80, last_row);
                check(opened == before + 1 && opened_path == L"C:\\fixture\\last.txt" && !window.Visible(),
                    "double-click opens the hit result and hides search at each DPI");
                state.rows.clear();
                ShowWindow(state.hwnd, SW_SHOWNOACTIVATE);
                click(WM_LBUTTONDOWN, 80, pulse::kResultsTop + 14);
                click(WM_LBUTTONDBLCLK, 80, pulse::kResultsTop + 14);
                check(state.selected == 1 && opened == before + 1 && window.Visible(),
                    "empty results ignore clicks and keep search open");
            }
            state.rows.resize(10);
            state.scroll_y = 33.5f;
            check(state.ResultRowAt(80, pulse::kResultsTop + 54) == 0 &&
                state.ResultRowAt(80, pulse::kResultsTop + 55) == 1 &&
                state.ResultRowAt(80, pulse::kResultsTop - 1) == -1 && state.ResultRowAt(80, 440) == -1,
                "row hit test uses fractional scroll and clips header and footer");
        }
        window.Shutdown();
        CoUninitialize();
        return failed ? 1 : 0;
    }
    if (text_render_only) {
        namespace typography = pulse::ui::typography;
        const auto previous_mode = typography::CurrentTextRenderMode();
        output /= L"text-render";
        std::filesystem::create_directories(output);
        pulse::GlobalSearchWindow window;
        window.SetAppearance(false, pulse::ui::WindowEffect::None, L"", D2D1::ColorF(0x0078d4));
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
        WNDCLASSW cls{};
        cls.lpfnWndProc = pulse::GlobalSearchWindowTestPeer::State::WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"Pulse.GlobalSearch.TextFixture";
        RegisterClassW(&cls);
        state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, cls.lpszClassName,
            L"", WS_POPUP | WS_CLIPCHILDREN, -30000, -30000, 780, 488, nullptr, nullptr, cls.hInstance, &state);
        state.edit = pulse::ui::CreateChildEdit(state.hwnd);
        check(state.hwnd && state.edit && state.EnsureTarget(), "create search text fixture without starting workers");
        if (state.target) {
            check(state.compositor.LumaTextAvailable(), "search text fixture loads the real LumaText backend");
            for (float scale : {1.0f, 1.25f, 1.5f, 1.75f}) for (bool dark : {false, true}) {
                state.scale = scale;
                state.dark = dark;
                SetWindowPos(state.hwnd, nullptr, 0, 0, state.Px(780), state.Px(488), SWP_NOMOVE | SWP_NOZORDER);
                state.Layout();
                state.query = L"季度";
                state.current_only = state.scope_tooltip_visible = true;
                state.current_folder_tip = L"\\\\server\\share\\复杂汉字照耀中文路径\\资料\n第二行：季度预算 A\u0301 English";
                state.scope_pointer_x = 180;
                state.scope_pointer_y = 260;
                for (auto mode : {typography::TextRenderMode::Auto, typography::TextRenderMode::Sharp,
                                  typography::TextRenderMode::Smooth}) {
                    typography::SetTextRenderMode(mode);
                    auto* dc = state.compositor.Dc();
                    dc->BeginDraw();
                    dc->Clear(state.Theme().bg);
                    const auto draws = [&] {
                        const auto* stats = state.compositor.GetLumaTextStats();
                        return stats ? stats->draw_calls : 0;
                    };
                    const auto expect_backend = [&](auto draw, const char* label) {
                        const auto before = draws();
                        draw();
                        check(mode == typography::TextRenderMode::Auto ? draws() > before : draws() == before, label);
                    };
                    expect_backend([&] {
                        state.Label(L"普通文字 照耀季度 A\u0301 English", {24, 28, 550, 64}, 17,
                            state.Rgb(state.Theme().text));
                    }, "DIP search label follows the selected backend");
                    expect_backend([&] {
                        state.Label(L"季度预算 高亮 English", {24, 84, 550, 120}, 17,
                            state.Rgb(state.Theme().text), true, typography::FontRole::Text, state.query);
                    }, "search range highlight follows the selected backend");
                    expect_backend([&] {
                        state.Label(L"很长的季度预算文件名照耀复杂汉字与后续内容.pdf", {24, 140, 210, 178}, 17,
                            state.Rgb(state.Theme().text), false, typography::FontRole::Text, state.query);
                    }, "narrow ellipsized search label follows the selected backend");
                    expect_backend([&] { state.DrawScopeTooltip(state.Theme()); },
                        "physical-pixel multiline tooltip follows the selected backend");
                    float dpi_x = 0, dpi_y = 0;
                    dc->GetDpi(&dpi_x, &dpi_y);
                    check(dpi_x == 96 * scale && dpi_y == 96 * scale,
                        "tooltip restores the search window DIP target DPI");
                    check(SUCCEEDED(dc->EndDraw()), "search text frame completes without a D2D error");
                    if (mode == typography::TextRenderMode::Auto) {
                        const auto name = L"search-" + std::to_wstring(static_cast<int>(scale * 100)) +
                            (dark ? L"-dark.png" : L"-light.png");
                        check(state.compositor.SaveSnapshot((output / name).c_str()), "capture actual search LumaText target");
                    }
                }
            }
            typography::SetTextRenderMode(typography::TextRenderMode::Auto);
            {
                pulse::ui::HighContrastFrameScope hc(true);
                const auto* stats = state.compositor.GetLumaTextStats();
                const auto before = stats ? stats->draw_calls : 0;
                state.Paint(false);
                stats = state.compositor.GetLumaTextStats();
                check(stats && stats->draw_calls == before && !state.compositor.NeedsRecovery(),
                    "high contrast search labels and tooltip retain DirectWrite fallback");
            }
        }
        window.Shutdown();
        typography::SetTextRenderMode(previous_mode);
        CoUninitialize();
        return failed ? 1 : 0;
    }
    if (appearance_only) {
        std::filesystem::create_directories(output);
        pulse::GlobalSearchWindow window;
        window.SetAppearance(false, pulse::ui::WindowEffect::None, L"", D2D1::ColorF(0x8040b0));
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
        using Focus = pulse::GlobalSearchWindowTestPeer::State::Focus;
        WNDCLASSW cls{};
        cls.lpfnWndProc = pulse::GlobalSearchWindowTestPeer::State::WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"Pulse.GlobalSearch.AppearanceFixture";
        RegisterClassW(&cls);
        state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, cls.lpszClassName,
            L"", WS_POPUP | WS_CLIPCHILDREN, 100, 100, 780, 488, nullptr, nullptr, cls.hInstance, &state);
        state.edit = pulse::ui::CreateChildEdit(state.hwnd);
        check(state.hwnd && state.edit, "create search appearance fixture without starting workers");
        if (state.hwnd && state.edit) {
            SetWindowSubclass(state.edit, pulse::GlobalSearchWindowTestPeer::State::EditProc, 1,
                reinterpret_cast<DWORD_PTR>(&state));
            ShowWindow(state.hwnd, SW_SHOW);
            state.Layout();
            state.current_folder = L"C:\\fixture";
            state.FocusControl(Focus::Edit);
            SendMessageW(state.edit, WM_KEYDOWN, VK_TAB, 0);
            check(state.focus == Focus::Name && !state.content_mode && GetFocus() == state.hwnd,
                "Tab leaves IME edit for visible name mode without changing query mode");
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_RIGHT, 0);
            check(state.focus == Focus::Content && state.content_mode,
                "arrow key selects visible content mode");
            state.Cancel();
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_TAB, 0);
            check(state.focus == Focus::Everywhere, "Tab reaches scope controls");
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_RIGHT, 0);
            check(state.focus == Focus::Current && state.current_only,
                "arrow key switches to current folder scope");
            state.Cancel();
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_LEFT, 0);
            check(!state.current_only && state.focus == Focus::Everywhere,
                "arrow key switches back to everywhere scope");
            state.Cancel();
            BYTE keyboard[256]{};
            GetKeyboardState(keyboard);
            BYTE shifted[256]{};
            std::copy_n(keyboard, 256, shifted);
            shifted[VK_SHIFT] |= 0x80;
            SetKeyboardState(shifted);
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_TAB, 0);
            SetKeyboardState(keyboard);
            check(state.focus == Focus::Content, "reverse Tab traversal returns to previous mode control");
            state.content_mode = false;
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_SPACE, 0);
            check(state.content_mode, "Space activates focused mode");
            state.Cancel();
            state.composing = true;
            const auto focus = state.focus;
            check(!state.Key(VK_TAB) && !state.Key(VK_RETURN) && state.focus == focus,
                "IME composition keeps Tab and Enter with native editor");
            state.composing = false;
            for (int i = 0; i < 20; ++i)
                state.rows.push_back({L"Retained result.xlsx", L"C:\\fixture\\result.xlsx", L"retained snippet", false});
            state.total = state.rows.size();
            state.scroll_y = 176; state.selected = 3;
            const auto generation = state.generation;
            window.SetAppearance(true, pulse::ui::WindowEffect::MicaAlt, L"", D2D1::ColorF(0x0078d4));
            SendMessageW(state.hwnd, WM_THEMECHANGED, 0, 0);
            check(state.dark && state.effect == pulse::ui::WindowEffect::MicaAlt && state.rows.size() == 20 &&
                state.rows[0].snippet == L"retained snippet" && state.scroll_y == 176 &&
                state.selected == 3 && state.generation == generation,
                "theme and effect refresh preserve results, selection, scroll and query generation");
            state.FocusControl(Focus::Current);
            check(Capture(state, (output / L"keyboard-scope-focus.png").wstring()), "capture focused scope control");
            {
                pulse::ui::HighContrastFrameScope hc(true);
                state.ApplyAppearance();
                check(RowPixelMatches(state, state.selected, 70, 14, state.Theme().fill_selected),
                    "selected high contrast row paints the system highlight background");
                check(Capture(state, (output / L"selected-high-contrast.png").wstring()), "capture high contrast selected result and focus");
            }
            state.ApplyAppearance();
            state.FocusControl(Focus::Results);
            bool opened = false;
            window.SetResultCallback([&](const std::wstring& path, pulse::GlobalSearchWindow::ResultAction action) {
                opened = path == L"C:\\fixture\\result.xlsx" && action == pulse::GlobalSearchWindow::ResultAction::Open;
            });
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_RETURN, 0);
            check(opened && !window.Visible(), "Enter opens focused result and hides search");
            ShowWindow(state.hwnd, SW_SHOW);
            state.current_folder.clear();
            state.FocusControl(Focus::Everywhere);
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_TAB, 0);
            check(state.focus == Focus::Sort, "Tab skips unavailable current folder scope and reaches Sort");
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_TAB, 0);
            check(state.focus == Focus::Group, "Tab reaches Group");
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_TAB, 0);
            check(state.focus == Focus::Results, "Tab reaches Results after the ordering controls");
            SendMessageW(state.hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
            check(!window.Visible(), "Escape hides search from result focus");
        }
        window.Shutdown();
        {
            pulse::ui::QuickPreviewWindow preview;
            check(preview.Initialize(nullptr, WM_APP + 1, WM_APP + 2), "create preview appearance fixture");
            check(pulse::ui::QuickPreviewAppearanceProbe::Check(preview),
                "preview appearance preserves content, scroll, selection, find query and generation");
            check(pulse::ui::QuickPreviewAppearanceProbe::Snapshot(preview, std::filesystem::absolute(output), false),
                "capture production light quick preview with owned text fixture");
            check(pulse::ui::QuickPreviewAppearanceProbe::Snapshot(preview, std::filesystem::absolute(output), true),
                "capture production dark quick preview with the same text fixture");
            check(pulse::ui::QuickPreviewAppearanceProbe::TextEndVisible(preview),
                "text end remains reachable above footer and footer does not select text");
        }
        CoUninitialize(); return failed ? 1 : 0;
    }
    pulse::bench::ContentSearchFixture isolation;
    if (!isolation.Initialize(output, L"isolation")) {
        check(false, "initialize private content database and storage sentinels");
        std::cerr << "[INFO] fixture stage=" << isolation.Stage() << " error=" << GetLastError() << std::endl;
        std::wcerr << L"[INFO] attempted=" << isolation.AttemptedPath() << L" fs_error=" << isolation.FilesystemError() << std::endl;
        CoUninitialize(); return 1;
    }
    std::wcout << L"[INFO] private content fixture: " << isolation.Root() << '\n';
    const auto check_sentinels = [&] {
        check(isolation.DefaultConfigurationUnchanged(), "private default configuration sentinel stays unchanged");
        check(isolation.LocatorUnchanged(), "private file locator sentinel stays unchanged");
    };
    if (smooth_only) {
        pulse::index::IndexClient filenames;
        pulse::index::NetworkAgentClient network;
        uint32_t request = 0;
        pulse::GlobalSearchWindow fixture;
        if (!pulse::GlobalSearchWindowTestPeer::BindDatabase(fixture, isolation.DatabasePath())) {
            check(false, "bind smooth-scroll client to private content database");
            CoUninitialize(); return 1;
        }
        fixture.BindFilenameClients(filenames, network, request);
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(fixture);
        // Use the production window procedure and compositor without Show(),
        // whose normal lifecycle starts the independent content search client.
        WNDCLASSW cls{};
        cls.lpfnWndProc = pulse::GlobalSearchWindowTestPeer::State::WindowProc;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"Pulse.GlobalSearch.SmoothFixture";
        RegisterClassW(&cls);
        state.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP, cls.lpszClassName, L"",
            WS_POPUP | WS_CLIPCHILDREN, 100, 100, 780, 488, nullptr, nullptr, cls.hInstance, &state);
        state.edit = pulse::ui::CreateChildEdit(state.hwnd);
        check(state.hwnd && state.edit, "create real popup controls without starting search workers");
        if (state.hwnd && state.edit) {
            ShowWindow(state.hwnd, SW_SHOWNOACTIVATE);
            state.Layout();
            state.motion_override = 1;
            for (int i = 0; i < 30; ++i)
                state.rows.push_back({L"Result " + std::to_wstring(i), L"C:\\fixture\\result.txt", {}, false});
            const auto start = pulse::ui::AnimationTimeMs();
            SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-15)), 0);
            check(state.scroll_motion.Pending() && state.scroll_y < 33.0f,
                "partial wheel starts continuous scrolling instead of discarding delta");
            state.TickMotion(start + 80);
            check(state.scroll_y > 14.0f && state.scroll_y < 33.0f && state.scroll_motion.Pending(),
                "popup has a fractional intermediate frame before the 33 DIP target");
            check(SelectionMarkerMatches(state, 1), "painted selection marker follows the actual fractional offset");
            const auto settle = [&](uint64_t now) {
                for (uint64_t step = 1; step <= 30 && state.scroll_motion.Pending(); ++step)
                    state.TickMotion(now + step * 50);
            };
            settle(start + 80);
            check(std::abs(state.scroll_y - 33.0f) < 0.1f && !state.scroll_motion.Pending() &&
                !KillTimer(state.hwnd, pulse::kScrollTimer), "partial wheel settles exactly and releases its timer");

            state.scroll_y = 0; state.StopScroll();
            SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-15)), 0);
            state.TickMotion(pulse::ui::AnimationTimeMs() + 80);
            state.Paint();
            const int expected = static_cast<int>((80.0f + state.scroll_y) / 88.0f);
            SendMessageW(state.hwnd, WM_LBUTTONDOWN, 0, MAKELPARAM(80, static_cast<WORD>(pulse::kResultsTop + 80)));
            check(expected == 1 && state.selected == expected && !state.scroll_motion.Pending(),
                "click selects the displayed partial row and cancels scrolling");

            state.scroll_y = state.MaxScroll() - 1.0f;
            state.StopScroll();
            SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
            settle(pulse::ui::AnimationTimeMs());
            check(state.scroll_y == state.MaxScroll() && !state.scroll_motion.Pending(),
                "scrolling clamps at the lower content boundary and stops");
            state.motion_override = 0;
            SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(WHEEL_DELTA)), 0);
            check(!state.scroll_motion.Pending() && std::abs(state.scroll_y - (state.MaxScroll() - 264.0f)) < 0.1f,
                "disabled motion applies the complete wheel delta immediately");

            state.sort = pulse::global_search::Sort::Name;
            for (int i = 0; i < 20; ++i) {
                const auto name = L"Result " + std::to_wstring(i) + L".txt";
                state.local_result.hits.push_back({L"C:\\fixture\\" + name, name, false});
            }
            state.local_result.total = state.local_result.hits.size();
            state.MergeFilenames();
            state.scroll_y = 3 * pulse::kRow; state.selected = 0;
            state.motion_override = 1;
            state.Scroll(2 * pulse::kRow);
            const auto scroll_start = pulse::ui::AnimationTimeMs();
            state.TickMotion(scroll_start + 70);
            const auto anchor = state.AnchorResults();
            state.network_result.hits = {{L"C:\\fixture\\0.txt", L"0.txt", false}};
            state.network_result.total = 1;
            state.MergeFilenames();
            const int relocated = state.FindRow(anchor.visible);
            check(relocated == anchor.visible.index + 1 && state.scroll_motion.Pending() &&
                std::abs(state.ResultLayout().ItemRect(relocated).top - anchor.visible_top) < 0.1f,
                "a late result before the visible anchor preserves its position and active wheel motion");
            state.TickMotion(scroll_start + 1000);
            check(!state.scroll_motion.Pending() && std::abs(state.scroll_y - 6 * pulse::kRow) < 0.1f,
                "the wheel settles at the anchored destination after a provider update");

            SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-15)), 0);
            check(state.scroll_motion.Pending(), "start momentum before replacing search results");
            state.local_result.hits = {{L"C:\\fixture\\new.txt", L"new.txt", false}};
            state.local_result.total = 1;
            state.network_result = {};
            state.local_ready = state.network_ready = true;
            state.MergeFilenames();
            state.TickMotion(pulse::ui::AnimationTimeMs() + 1000);
            check(state.rows.size() == 1 && state.scroll_y == 0 && !state.scroll_motion.Pending() &&
                !KillTimer(state.hwnd, pulse::kScrollTimer), "replacing results clamps the offset and cancels momentum");

            bool opened = false;
            state.result_callback = [&](const std::wstring&, pulse::GlobalSearchWindow::ResultAction) { opened = true; };
            state.query = L"new";
            SetWindowTextW(state.edit, L"different");
            if (state.query != L"different") state.Changed();
            check(state.previous_results && state.previous_results->query == L"new" && state.busy &&
                state.previous_results->rows.front().name == L"new.txt" && state.rows.empty(),
                "editing the query briefly retains the previous result view");
            state.Key(VK_RETURN);
            const auto first_row = MAKELPARAM(80, static_cast<WORD>(pulse::kResultsTop + 14));
            SendMessageW(state.hwnd, WM_LBUTTONDBLCLK, 0, first_row);
            check(!opened && state.ResultRowAt(80, pulse::kResultsTop + 14) == -1,
                "retained rows cannot be opened by keyboard or mouse");
            state.local_ready = true;
            state.MergeFilenames();
            check(state.previous_results.has_value(), "an empty early provider result keeps the retained view during the grace period");
            state.network_result.hits = {{L"C:\\fixture\\different.txt", L"different.txt", false}};
            state.network_result.total = 1;
            state.network_ready = true;
            state.MergeFilenames();
            check(!state.previous_results && state.rows.size() == 1 && state.ResultRowAt(80, pulse::kResultsTop + 14) == 0,
                "the latest provider replacement clears retained results and is immediately actionable");

            state.current_folder = L"C:\\fixture";
            state.focus = decltype(state.focus)::Current;
            state.ActivateFocusedControl();
            check(state.current_only && state.previous_results.has_value(), "changing scope also retains the old result view briefly");
            if (state.previous_results) state.previous_results->expires_at = pulse::ui::AnimationTimeMs();
            SendMessageW(state.hwnd, WM_TIMER, pulse::kResultHoldTimer, 0);
            check(!state.previous_results && state.busy && !KillTimer(state.hwnd, pulse::kResultHoldTimer),
                "a slow provider drops the retained view and continues showing loading status");
        }
        fixture.Shutdown();
        check_sentinels();
        CoUninitialize();
        return failed ? 1 : 0;
    }
    pulse::GlobalSearchWindow window;
    const auto shared_lifecycle = [&] {
        pulse::index::IndexClient shared_filenames;
        pulse::index::NetworkAgentClient shared_network;
        uint32_t next_request = 100;
        if (!pulse::GlobalSearchWindowTestPeer::BindDatabase(window, isolation.DatabasePath())) {
            check(false, "bind borrowed popup client to private content database");
            return;
        }
        window.BindFilenameClients(shared_filenames, shared_network, next_request);
        check(window.Show(nullptr, true, 1, output.wstring()), "Show supports borrowed filename clients");
        auto& shared_state = pulse::GlobalSearchWindowTestPeer::Get(window);
        check(shared_state.filenames == &shared_filenames && shared_state.network == &shared_network &&
            !shared_state.owned_filenames && !shared_state.owned_network,
            "Bound popup does not construct or Start duplicate filename clients");
        check(shared_state.generation == next_request && next_request > 100,
            "Popup consumes the owner's unique request id counter");
        const uint32_t previous = next_request;
        window.Hide();
        check(next_request > previous && shared_state.generation == next_request,
            "Hide invalidates the popup without resetting the owner's counter");
        const HWND popup = shared_state.hwnd;
        if (idle_only && popup) {
            check(shared_state.target && shared_state.release_graphics_at != 0, "hide schedules delayed graphics release");
            window.Show(nullptr, false, 1, output.wstring());
            SendMessageW(popup, WM_TIMER, pulse::kIdleGraphicsTimer, 0);
            check(window.Visible() && shared_state.target && !shared_state.release_graphics_at,
                  "reopening cancels the deadline and ignores stale timer messages");
            SetWindowTextW(shared_state.edit, L"retained-query");
            window.Hide();
            const auto start = GetTickCount64();
            SendMessageW(popup, WM_TIMER, pulse::kIdleGraphicsTimer, 0);
            check(shared_state.target && !shared_state.graphics_idle, "an early timer cannot discard the new surface");
            while (!shared_state.graphics_idle && GetTickCount64() - start < pulse::kIdleGraphicsDelayMs + 5000)
                Pump(100);
            const auto elapsed = GetTickCount64() - start;
            std::cout << "[METRIC] hidden_ms=" << elapsed << '\n';
            check(elapsed >= pulse::kIdleGraphicsDelayMs - 100 && shared_state.graphics_idle &&
                  !shared_state.target && !shared_state.compositor.Dc() && !shared_state.brush &&
                  !shared_state.write_factory && !shared_state.edit_format && !shared_state.order_menu &&
                  !KillTimer(popup, pulse::kIdleGraphicsTimer),
                  "a hidden popup releases composition, text and menu resources and stops its timer");
            SendMessageW(popup, WM_SETTINGCHANGE, 0, 0);
            SendMessageW(popup, WM_SIZE, SIZE_RESTORED, 0);
            shared_state.Paint();
            check(!shared_state.target, "hidden appearance and size messages do not recreate graphics");
            check(window.Show(nullptr, true, 1, output.wstring()) && window.Visible() &&
                  shared_state.target && shared_state.brush && shared_state.compositor.Dc() && shared_state.edit_format &&
                  shared_state.query == L"retained-query" && shared_state.filenames == &shared_filenames &&
                  shared_state.network == &shared_network && shared_state.hwnd == popup,
                  "reopen restores graphics, edit text and borrowed client bindings");
            shared_state.Paint();
            check(shared_state.target && !shared_state.compositor.NeedsRecovery(), "first frame renders after idle");
            window.Hide();
        }
        PostMessageW(popup, pulse::kIndexResult, previous, 0);
        PostMessageW(popup, pulse::kNetworkResult, previous, 0);
        window.Shutdown();
        MSG pending{};
        check(!PeekMessageW(&pending, popup, pulse::kIndexStatus, pulse::kNetworkResult, PM_REMOVE),
            "Shutdown drains queued search notifications before releasing the popup HWND");
    };
    if (routing_only || idle_only) {
        shared_lifecycle();
        check_sentinels();
        CoUninitialize();
        return failed ? 1 : 0;
    }
    if (storage_isolation_only) {
        pulse::index::IndexClient filenames;
        pulse::index::NetworkAgentClient network;
        uint32_t next_request = 0;
        window.BindFilenameClients(filenames, network, next_request);
        if (!pulse::GlobalSearchWindowTestPeer::BindDatabase(window, isolation.DatabasePath())) {
            check(false, "bind popup client to private content database");
            CoUninitialize(); return 1;
        }
        check(window.Show(nullptr, true, 1, output.wstring()), "Show starts isolated Instant content client");
        auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
        const auto files = isolation.Root() / L"files";
        std::filesystem::create_directories(files);
        std::ofstream(files / L"needle.txt") << "A real global-search-fixture-needle text document.";
        pulse::index::ContentIndexConfig config; config.roots = {{files.wstring()}};
        state.contents.Resume(); state.contents.Configure(config);
        const auto config_deadline = GetTickCount64() + 5000;
        while ((!state.contents.ConfigurationReady() || !pulse::index::config_storage::SameConfig(state.contents.GetConfig(), config)) &&
            GetTickCount64() < config_deadline) Pump(30);
        check(isolation.ConfigurationMatches(config), "Instant popup writes only the selected database configuration");
        state.current_folder = files.wstring(); state.content_mode = true; state.current_only = true;
        SetWindowTextW(state.edit, L"global-search-fixture-needle");
        state.Search();
        const auto query_deadline = GetTickCount64() + 15000;
        while (state.busy && GetTickCount64() < query_deadline) Pump(30);
        check(!state.busy && state.rows.size() == 1 && state.rows[0].name == L"needle.txt" &&
            state.rows[0].snippet.find(L"global-search-fixture-needle") != std::wstring::npos,
            "real Instant helper queries the selected private content configuration");
        window.Shutdown();
        shared_lifecycle();
        check_sentinels();
        CoUninitialize(); return failed ? 1 : 0;
    }
    if (!pulse::GlobalSearchWindowTestPeer::BindDatabase(window, isolation.DatabasePath())) {
        check(false, "bind popup client to private content database");
        CoUninitialize(); return 1;
    }
    check(window.Show(nullptr, true, 1, output.wstring()), "Show creates independent visible window");
    auto& state = pulse::GlobalSearchWindowTestPeer::Get(window);
    check(window.Visible() && GetFocus() == state.edit, "Show focuses native IME edit");
    check(GetWindow(state.hwnd, GW_OWNER) == nullptr, "Hidden main owner cannot hide popup");
    check((GetWindowLongPtrW(state.hwnd, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) != 0,
        "Popup uses the main window no-redirection composition style");
    state.Cancel();
    check(Capture(state, (output / L"empty-dark.png").wstring()), "Capture empty dark");
    check(state.empty_art.Get() != nullptr, "Existing empty-state SVG resource renders successfully");

    SetWindowTextW(state.edit, L"季度预算");
    state.Cancel(); state.content_mode = true;
    state.rows = {
        {L"2026 年第三季度预算.xlsx", L"D:\\工作\\财务\\2026 年第三季度预算.xlsx", L"本次季度预算总额为 128 万元，主要用于产品研发…", false},
        {L"项目预算评审.pdf", L"D:\\工作\\项目资料\\项目预算评审.pdf", L"季度预算调整方案已通过评审，将于下周执行。", false},
        {L"预算会议纪要.docx", L"C:\\Users\\SS\\Documents\\预算会议纪要.docx", L"会议确认季度预算与部门年度计划保持一致。", false}
    };
    state.total = state.rows.size();
    check(Capture(state, (output / L"content-dark.png").wstring()), "Capture content dark");
    state.Key(VK_DOWN); check(state.selected == 1, "Arrow down selects next row");
    state.Key(VK_UP); check(state.selected == 0, "Arrow up selects previous row");
    state.composing = true;
    check(!state.Key(VK_RETURN) && window.Visible(), "IME Enter is not intercepted");
    state.composing = false;
    const auto rows = state.rows;
    window.Show(nullptr, false, 1.5f, output.wstring()); state.Cancel();
    state.scale = 1.5f;
    SetWindowPos(state.hwnd, nullptr, 0, 0, state.Px(780), state.Px(488), SWP_NOMOVE | SWP_NOZORDER);
    state.Layout();
    state.rows = rows; state.total = rows.size(); state.content_mode = true;
    check(Capture(state, (output / L"content-light-150.png").wstring()), "Capture content light 150 percent DPI");
    state.content_mode = false;
    for (int i = 0; i < 14; ++i) state.rows.push_back({L"预算文档 " + std::to_wstring(i) + L".txt", L"D:\\工作\\财务\\预算文档.txt", L"", false});
    state.total = state.rows.size(); state.selected = static_cast<int>(state.rows.size()) - 1; state.ClampSelection();
    check(state.scroll_y > 0 && static_cast<float>(state.selected + 1) * 88 <= state.scroll_y + state.ViewHeight() + 0.1f,
        "Keyboard selection scrolls into viewport");
    check(Capture(state, (output / L"filename-light-150.png").wstring()), "Capture filename scrolling");
    state.content_mode = true; state.selected = 0; state.scroll_y = 0; state.motion_override = 0;
    SendMessageW(state.hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, static_cast<WORD>(-WHEEL_DELTA)), 0);
    const float scrolled_offset = state.scroll_y;
    check(scrolled_offset > 0, "Mouse wheel scrolls away from selected first result");
    for (int phase = 0; phase < 3; ++phase) {
        pulse::index::ContentSearchUpdate update;
        update.progress.generation = state.generation;
        update.progress.done = phase == 2;
        if (phase == 1) {
            pulse::index::ContentHit hit;
            hit.name = L"appended.txt"; hit.path = L"D:\\appended.txt";
            update.hits.push_back(std::move(hit));
        }
        pulse::index::ContentRefreshTestPeer::Queue(state.contents, std::move(update));
        SendMessageW(state.hwnd, pulse::kContentResult, 0, 0);
        check(state.scroll_y == scrolled_offset && state.selected == 0,
            "Content progress, appended hits and completion preserve mouse scroll");
    }
    state.Key(VK_DOWN);
    check(static_cast<float>(state.selected) * 88 >= state.scroll_y &&
        static_cast<float>(state.selected + 1) * 88 <= state.scroll_y + state.ViewHeight() + 0.1f,
        "Keyboard navigation still reveals selection after mouse scrolling");
    state.motion_override = -1;
    state.rows.clear(); state.total = 0; state.busy = true;
    check(Capture(state, (output / L"loading-light-150.png").wstring()), "Capture loading");
    state.busy = false;
    check(Capture(state, (output / L"no-results-light-150.png").wstring()), "Capture no results");
    state.error = pulse::l10n::Get(pulse::l10n::StringId::GlobalSearchFailed);
    check(Capture(state, (output / L"error-light-150.png").wstring()), "Capture error");
    state.error.clear();
    const auto test_accent = D2D1::ColorF(0xc08040);
    for (const auto effect : {pulse::ui::WindowEffect::None, pulse::ui::WindowEffect::Mica,
        pulse::ui::WindowEffect::MicaAlt, pulse::ui::WindowEffect::Acrylic}) {
        window.SetAppearance(true, effect, L"", test_accent);
        for (int frame = 0; frame < 3; ++frame) { state.Paint(); Pump(30); }
        check(state.target.Get() == state.compositor.Dc() && !state.compositor.NeedsRecovery() &&
            state.effect == effect && state.Theme().accent.r == test_accent.r,
            "Shared compositor renders selected material and accent");
        DWORD actual_backdrop = 0;
        const DWORD expected_backdrop = effect == pulse::ui::WindowEffect::None ? 1 :
            effect == pulse::ui::WindowEffect::Mica ? 2 : effect == pulse::ui::WindowEffect::Acrylic ? 3 : 4;
        check(SUCCEEDED(DwmGetWindowAttribute(state.hwnd, DWMWA_SYSTEMBACKDROP_TYPE,
            &actual_backdrop, sizeof(actual_backdrop))) && actual_backdrop == expected_backdrop,
            "DWM window has the requested system backdrop type");
        check(state.compositor.UsesTransparentComposition(), "Popup composition preserves alpha");
        Microsoft::WRL::ComPtr<ID2D1Image> source;
        Microsoft::WRL::ComPtr<ID2D1Bitmap1> source_bitmap, sample;
        auto* dc = state.compositor.Dc();
        dc->GetTarget(&source);
        HRESULT sampled = source.As(&source_bitmap);
        const auto properties = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (SUCCEEDED(sampled)) sampled = dc->CreateBitmap(D2D1::SizeU(1, 1), nullptr, 0, properties, &sample);
        const D2D1_RECT_U area{15, 300, 16, 301};
        if (SUCCEEDED(sampled)) sampled = sample->CopyFromBitmap(nullptr, source_bitmap.Get(), &area);
        D2D1_MAPPED_RECT pixel{};
        if (SUCCEEDED(sampled)) sampled = sample->Map(D2D1_MAP_OPTIONS_READ, &pixel);
        int alpha = -1;
        if (SUCCEEDED(sampled)) { alpha = pixel.bits[3]; sample->Unmap(); }
        check(effect == pulse::ui::WindowEffect::None ? alpha == 255 : alpha > 0 && alpha < 255,
            "Body stays translucent for DWM material and opaque for None");
    }
    const auto wallpaper = (output / L"empty-dark.png").wstring();
    window.SetAppearance(false, pulse::ui::WindowEffect::MicaAlt, wallpaper, test_accent);
    const auto image_deadline = GetTickCount64() + 5000;
    while (!state.material.SourceBitmap(wallpaper) && GetTickCount64() < image_deadline) Pump(30);
    for (int frame = 0; frame < 3; ++frame) { state.Paint(); Pump(30); }
    check(state.material.SourceBitmap(wallpaper) != nullptr && !state.backdrop,
        "Custom background uses shared async material instead of DWM");
    check(state.compositor.SaveSnapshot((output / L"material-custom.png").c_str()), "Capture shared custom background material");
    window.SetAppearance(false, pulse::ui::WindowEffect::None, wallpaper, test_accent);
    for (int frame = 0; frame < 3; ++frame) { state.Paint(); Pump(30); }
    check(state.compositor.SaveSnapshot((output / L"material-image.png").c_str()), "Capture image background without effect");
    window.SetAppearance(false, pulse::ui::WindowEffect::None, L"", pulse::ui::GetAccentColor());
    state.local_result.hits = {{L"C:\\fixture\\same.txt", L"same.txt", false}};
    state.local_result.total = 1;
    state.network_result.hits = {{L"c:\\FIXTURE\\SAME.txt", L"SAME.txt", false}, {L"\\\\server\\share\\network.txt", L"network.txt", false}};
    state.network_result.total = 2; state.local_ready = state.network_ready = true;
    state.MergeFilenames();
    check(state.rows.size() == 2 && state.total == 2 && !state.busy, "Local and network merge deduplicates Windows paths");
    state.error.clear(); state.content_mode = true; state.current_only = true;
    const auto files = isolation.Root() / L"files";
    std::filesystem::create_directories(files);
    std::ofstream(files / L"needle.txt") << "A real global-search-fixture-needle text document.";
    state.current_folder = files.wstring();
    pulse::index::ContentIndexConfig config; config.roots = {{files.wstring()}};
    state.contents.Resume(); state.contents.Configure(config);
    const auto config_deadline = GetTickCount64() + 5000;
    while (state.contents.GetConfig().roots.empty() && GetTickCount64() < config_deadline) Pump(30);
    SetWindowTextW(state.edit, L"global-search-fixture-needle");
    state.Search();
    const auto query_deadline = GetTickCount64() + 15000;
    while (state.busy && GetTickCount64() < query_deadline) Pump(30);
    check(!state.busy && state.rows.size() == 1 && state.rows[0].name == L"needle.txt" &&
        state.rows[0].snippet.find(L"global-search-fixture-needle") != std::wstring::npos, "Real Instant content query delivers hit and snippet without result store");
    check(Capture(state, (output / L"real-content.png").wstring()), "Capture real content result");
    SetWindowTextW(state.edit, L"pulse-global-search-cancellation-fixture");
    state.Search();
    check(state.contents.CurrentGeneration() == state.generation, "Content query dispatched to independent async client");
    const auto generation = state.generation;
    const auto started = GetTickCount64();
    state.Key(VK_ESCAPE);
    check(!window.Visible() && state.generation != generation && state.contents.CurrentGeneration() == 0, "Escape hides and invalidates/cancels content generation");
    check(GetTickCount64() - started < 250, "Hide does not join search worker");
    check(window.Show(nullptr, true, 1, output.wstring()), "Show resumes after cancellation");
    state.Cancel(); window.Shutdown();
    check(!window.Visible(), "Shutdown releases window");
    check(isolation.ConfigurationMatches(config), "Instant popup writes only the selected database configuration");
    shared_lifecycle();
    check_sentinels();
    CoUninitialize();
    return failed ? 1 : 0;
}
