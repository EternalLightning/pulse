// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../common/windows_compat.h"
#include "../ui/ui_renderer_internal.h"
#include "../app/app_file_picker.h"
#include "../app/file_check_hash.h"
#include "../app/app_state.h"
#include <filesystem>
#include <iostream>

namespace {
bool CaptureSnapshot(pulse::ui::Compositor& compositor, std::string_view name) {
    using pulse::ui::ComPtr;
    ComPtr<ID2D1Image> image;
    compositor.Dc()->GetTarget(&image);
    ComPtr<ID2D1Bitmap1> target;
    if (!image.get() || FAILED(image->QueryInterface(IID_PPV_ARGS(&target)))) return false;
    const auto size = target->GetPixelSize();
    ComPtr<ID2D1Bitmap1> readable;
    const auto props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        target->GetPixelFormat(), 96, 96);
    if (FAILED(compositor.Dc()->CreateBitmap(size, nullptr, 0, props, &readable)) ||
        FAILED(readable->CopyFromBitmap(nullptr, target.get(), nullptr))) return false;
    D2D1_MAPPED_RECT pixels{};
    if (FAILED(readable->Map(D2D1_MAP_OPTIONS_READ, &pixels))) return false;
    struct Unmap {
        ID2D1Bitmap1* bitmap;
        ~Unmap() { bitmap->Unmap(); }
    } unmap{readable.get()};
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return false;
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(size.width, size.height))) return false;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&format)) ||
        FAILED(frame->WritePixels(size.height, pixels.pitch, pixels.pitch * size.height, pixels.bits)) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;
    STATSTG stats{};
    HGLOBAL memory = nullptr;
    if (FAILED(stream->Stat(&stats, STATFLAG_NONAME)) ||
        FAILED(GetHGlobalFromStream(stream.get(), &memory))) return false;
    const auto* bytes = static_cast<const BYTE*>(GlobalLock(memory));
    if (!bytes) return false;
    struct Unlock {
        HGLOBAL memory;
        ~Unlock() { GlobalUnlock(memory); }
    } unlock{memory};
    // The runner persists PNGs; the fixture never requests filesystem writes.
    constexpr char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::cout << "[SNAPSHOT] " << name << ' ';
    const auto length = static_cast<size_t>(stats.cbSize.QuadPart);
    for (size_t i = 0; i < length; i += 3) {
        const unsigned value = (static_cast<unsigned>(bytes[i]) << 16) |
            (i + 1 < length ? static_cast<unsigned>(bytes[i + 1]) << 8 : 0) |
            (i + 2 < length ? bytes[i + 2] : 0);
        const char encoded[] = {digits[(value >> 18) & 63], digits[(value >> 12) & 63],
            i + 1 < length ? digits[(value >> 6) & 63] : '=', i + 2 < length ? digits[value & 63] : '='};
        std::cout.write(encoded, 4);
    }
    std::cout << '\n';
    return std::cout.good();
}
}

int main(int argc, char** argv) {
    using namespace pulse;
    std::cout << "[INFO] isolated UI fixture started" << std::endl;
    compat::EnableDpiAwareness();
    std::cout << "[INFO] DPI initialized" << std::endl;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    std::cout << "[INFO] COM and strings initialized" << std::endl;
    int failures = 0, checks = 0;
    const auto check = [&](bool ok, const char* label) {
        ++checks;
        if (!ok) { ++failures; std::cout << "[FAIL] " << label << '\n'; }
    };
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr); wc.lpfnWndProc = DefWindowProcW;
    wc.lpszClassName = L"PulseFileCheckFixture";
    RegisterClassW(&wc);
    const HWND window = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 1280, 900, nullptr, nullptr, wc.hInstance, nullptr);
    std::cout << "[INFO] fixture window created" << std::endl;
    if (argc == 2 && std::string_view(argv[1]) == "--picker") {
        auto state = std::make_unique<AppState>();
        state->isolatedTest = true;
        state->appPrefs.persist = state->places.persist = state->ctxMenuPrefs.persist = state->searchHistory.persist = false;
        state->hwnd = window;
        ui::FilePickerSpec spec;
        spec.mode = ui::PickerMode::Save;
        spec.initial_path = std::filesystem::absolute(L"bench_data").wstring();
        spec.filename = L"pulse-picker-" + std::to_wstring(GetCurrentProcessId()) + L".sha256";
        const auto expected = std::filesystem::path(spec.initial_path) / spec.filename;
        const auto timer = SetTimer(window, 1, 250, [](HWND owner, UINT, UINT_PTR, DWORD) {
            static int attempts = 0;
            EnumThreadWindows(GetCurrentThreadId(), [](HWND picker, LPARAM source) -> BOOL {
                if (GetWindow(picker, GW_OWNER) != reinterpret_cast<HWND>(source)) return TRUE;
                wchar_t name[64]{};
                GetClassNameW(picker, name, 64);
                if (wcscmp(name, L"PulseFilePicker")) return TRUE;
                if (++attempts > 36) PostMessageW(picker, WM_CLOSE, 0, 0);
                else EnumChildWindows(picker, [](HWND edit, LPARAM) -> BOOL {
                    wchar_t value[128]{};
                    GetWindowTextW(edit, value, 128);
                    if (std::wstring_view(value).starts_with(L"pulse-picker-"))
                        PostMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);
                    return TRUE;
                }, 0);
                return FALSE;
            }, reinterpret_cast<LPARAM>(owner));
        });
        std::wstring chosen;
        const bool picked = timer && PickPulsePath(*state, window, spec, chosen, {}, false);
        KillTimer(window, timer);
        check(picked && std::filesystem::path(chosen) == expected, "save picker accepts a new checksum path");
        if (picked && std::filesystem::path(chosen) == expected) {
            std::atomic_bool cancel = false;
            const auto input = std::filesystem::absolute(L"version.txt").wstring();
            const auto hashes = RunFileCheckHash(input, L"", true, cancel, 2);
            const bool saved = hashes.ok && SaveFileCheckHash(input, chosen, hashes.values[2], true) == L"Checksum saved.";
            check(saved && RunFileCheckHash(input, chosen, true, cancel).ok, "save and verify chosen checksum");
            if (saved) std::filesystem::remove(expected);
        }
        state->hwnd = nullptr;
        state.reset();
        DestroyWindow(window);
        CoUninitialize();
        std::cout << (failures ? "[FAIL]" : "[PASS]") << " save picker" << std::endl;
        return failures;
    }
    ui::Compositor compositor;
    if (!window || !compositor.Init(window)) {
        std::wcerr << L"[FAIL] isolated compositor: " << compositor.InitializationError() << '\n';
        return 2;
    }
    ui::MainRenderer renderer;
    renderer.SetCompositor(&compositor);
    ui::fluent::Painter painter(&compositor);
    ui::WindowViewModel vm;

    using H = ui::HitTestResult;
    vm.settings_open = true;
    vm.settings_page = 13;
    for (const auto language : {L"zh-CN", L"en-US"}) {
        l10n::SetLanguage(language);
        const bool zh = language[0] == L'z';
        check(l10n::Get(l10n::StringId::SettingsFileCheck) == (zh ? L"文件校验" : L"File check"), "localized title");
        for (float scale : {1.0f, 1.25f}) {
            compositor.RecreateTextFormats(scale);
            renderer.SetScale(scale);
            painter.SetScale(scale);
            for (int width : {320, 720, 1280}) {
                const auto bounds = D2D1::RectF(0, 0, width * scale, 900 * scale);
                compositor.Resize(static_cast<int>(bounds.right), static_cast<int>(bounds.bottom));
                for (bool dark : {false, true}) {
                    vm.dark = dark;
                    const auto theme = ui::MakeTheme(dark, ui::HexColor(0x0078D4));
                    painter.BeginFrame(theme);
                    for (int step = 0; step < 3; ++step) {
                        vm.settings_file_check = {};
                        auto& left = vm.settings_file_check[0];
                        auto& right = vm.settings_file_check[1];
                        if (step) {
                            left.file = right.file = LR"(C:\Fixture\中文样本\PulseSetup-1.7.1.0.exe)";
                            left.reference = left.file + L".sig";
                            right.reference = dark ? L"22fcd1b9af4a09c1673bce95e47aa5b54ac83b692468129248366c2b80e8b180"
                                                   : right.file + L".sha256";
                            left.busy = right.busy = step == 1;
                            if (step == 2) {
                                right.status = zh ? L"SHA256 校验通过。" : L"SHA256 checksum matches.";
                                left.values[left.algorithm] = L"22fcd1b9af4a09c1673bce95e47aa5b54ac83b692468129248366c2b80e8b180";
                            }
                        }
                        compositor.Dc()->BeginDraw();
                        renderer.Render(vm, bounds, theme);
                        check(SUCCEEDED(compositor.Dc()->EndDraw()), "render");
                        const auto layout = ui::MakeSettingsLayout(vm, bounds, scale, renderer.TitleBarHeight(), 28 * scale, &painter);
                        const auto& a = layout.checks[0];
                        const auto& b = layout.checks[1];
                        check(a.bounds.bottom < b.bounds.top && a.bounds.left == b.bounds.left && a.bounds.right == b.bounds.right, "stacked cards");
                        check(layout.nav_row[13].bottom < layout.nav_row[3].top, "tools navigation");
                        check(a.actions[ui::CheckAlgorithm].right - a.actions[ui::CheckAlgorithm].left <= 336 * scale,
                            "algorithm dropdown width");
                        for (const auto& card : layout.checks) {
                            for (int path = 0; path < 2; ++path) {
                                const auto field = card.actions[path ? ui::CheckReferencePath : ui::CheckFilePath];
                                const auto browse = card.actions[path ? ui::CheckReference : ui::CheckFile];
                                check(field.right > field.left && (field.right < browse.left || field.bottom < browse.top)
                                    && browse.right == card.title.right, "editable path and browse placement");
                            }
                            const auto submit = card.actions[step == 1 ? ui::CheckCancel : ui::CheckRun];
                            check(submit.right == card.title.right && submit.bottom == card.bounds.bottom - 16 * scale &&
                                submit.right - submit.left == 104 * scale, "compact bottom-right action");
                        }
                        if (step == 2) {
                            auto draft = vm;
                            auto& form = draft.settings_file_check[0];
                            const auto value = form.values[form.algorithm];
                            form.values = {};
                            ui::FileCheckMotion motion;
                            motion.Tick(form, 0, true);
                            const auto height = [&] {
                                const auto frame = ui::MakeSettingsLayout(draft, bounds, scale, renderer.TitleBarHeight(), 28 * scale, &painter);
                                return frame.checks[0].bounds.bottom;
                            };
                            const float collapsed = height();
                            form.values[form.algorithm] = value;
                            motion.Tick(form, 10, true);
                            check(motion.Tick(form, 60, true) && height() > collapsed && height() < a.bounds.bottom,
                                "hash reveal expands card progressively");
                            const float middle = height();
                            compositor.Dc()->BeginDraw();
                            renderer.Render(draft, bounds, theme);
                            check(SUCCEEDED(compositor.Dc()->EndDraw()), "render partial result");
                            compositor.Dc()->BeginDraw();
                            renderer.Render(vm, bounds, theme);
                            check(SUCCEEDED(compositor.Dc()->EndDraw()), "render settled result");
                            form.values = {};
                            motion.Tick(form, 60, true);
                            check(height() == middle && !form.Enabled(ui::CheckSave, 0), "reverse from visible result");
                            check(!motion.Tick(form, 300, true) && height() == collapsed, "collapse settles");
                            form.values[form.algorithm] = value;
                            check(!motion.Tick(form, 310, false) && height() == a.bounds.bottom, "reduced motion");
                        }
                        const auto controls = renderer.SettingsControls(vm, bounds);
                        int count = 0;
                        for (const auto& item : controls) {
                            if (item.region != H::SettingsFileCheck) continue;
                            ++count;
                            const auto r = item.control_bounds;
                            const auto& card = layout.checks[item.sub_index];
                            check(r.left >= card.bounds.left && r.right <= card.bounds.right && r.bottom < card.bounds.bottom, "control within card");
                            if (r.bottom >= layout.content.bottom) continue;
                            const auto hit = renderer.HitTest(vm, bounds, (r.left + r.right) / 2, (r.top + r.bottom) / 2);
                            check(hit.region == item.region && hit.index == item.index && hit.sub_index == item.sub_index, "button hit");
                        }
                        check(count == (step == 0 ? 10 : step == 1 ? 2 : dark ? 15 : 14), "available keyboard controls");
                        if (step == 2) {
                            vm.settings_scroll = renderer.SettingsMaxScroll(vm, bounds.right, bounds.bottom);
                            const auto scrolled = renderer.SettingsControls(vm, bounds);
                            const auto& run = scrolled.back();
                            const auto r = run.control_bounds;
                            const auto hit = renderer.HitTest(vm, bounds, (r.left + r.right) / 2, (r.top + r.bottom) / 2);
                            check(hit.region == H::SettingsFileCheck && hit.index == ui::CheckRun && hit.sub_index == 1,
                                "verification reachable after scrolling");
                            vm.settings_scroll = 0;
                        }
                        if (step == 2 && scale == 1 && ((zh && width == 1280) || (!zh && width == 320 && dark)))
                            check(CaptureSnapshot(compositor, std::to_string(width) + (zh && dark ? "1" : "")), "capture");
                    }
                }
            }
        }
    }
    painter.SetCompositor(nullptr);
    renderer.SetCompositor(nullptr);
    compositor.Shutdown();
    DestroyWindow(window);
    CoUninitialize();
    std::cout << (failures ? "[FAIL] " : "[PASS] ") << checks << " checks, " << failures << " failures" << std::endl;
    return failures ? 1 : 0;
}
