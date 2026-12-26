// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.

#include "resource_latency.h"
#include "../common/user_storage.h"
#include "../index/index_engine.h"
#include "../index/index_paths.h"
#include "../ops/ops_manager.h"
#include "../ui/thumbnail_cache.h"
#include <filesystem>
#include <fstream>
#include <future>

namespace pulse::index {
// Exercise the real tree builder and mmap publication without starting volume discovery,
// journal readers or the installed index service.
struct EngineTestAccess {
    static bench::Clock::time_point Rebuild(const std::wstring& path, std::promise<bench::Clock::time_point> begin) {
        Engine engine;
        Engine::VolState volume;
        volume.letter = L'Q';
        volume.kind = VolumeKind::Fixed;
        volume.volume_id = L"resource-fixture";
        std::vector<Engine::FrnNode> records(100000);
        for (size_t i = 0; i < records.size(); ++i) {
            auto& node = records[i];
            node.frn = i + 2;
            node.parent = i < 100 ? 1 : 2 + i % 100;
            node.is_dir = i < 100;
            node.name = (node.is_dir ? L"folder-" : L"document-") + std::to_wstring(i);
        }
        engine.running_ = true;
        begin.set_value(bench::Clock::now());
        bench::Require(engine.BuildMftTree(std::move(volume), 1, std::move(records)) &&
            engine.build_.nodes.size() == 100001, "index tree incomplete");
        bench::Require(engine.WriteBuildIndexFile(path, 1700000000) && engine.CommitMappedFile(path)
            && engine.LiveCount() == 100001, "index publication failed");
        return bench::Clock::now();
    }
};
}

namespace {
using namespace pulse::bench;
namespace disk = std::filesystem;

void Pump(DWORD wait_ms) {
    MsgWaitForMultipleObjectsEx(0, nullptr, wait_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

struct Image {
    std::wstring path;
    uint64_t modified;
    DWORD bytes;
};

Image WriteImage(const disk::path& root, unsigned id) {
    const auto path = root / (std::to_wstring(id) + L".bmp");
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = info.biHeight = 192;
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biSizeImage = 192 * 192 * 4;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(info);
    file.bfSize = file.bfOffBits + info.biSizeImage;
    std::vector<DWORD> pixels(192 * 192);
    for (unsigned i = 0; i < pixels.size(); ++i)
        pixels[i] = 0xff000000u | ((i + id * 7919u) * 257u);
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(&file), sizeof(file));
    output.write(reinterpret_cast<const char*>(&info), sizeof(info));
    output.write(reinterpret_cast<const char*>(pixels.data()), info.biSizeImage);
    output.close();
    WIN32_FILE_ATTRIBUTE_DATA data{};
    Require(output.good() && GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)
        && data.nFileSizeLow == file.bfSize, "image fixture write failed");
    return {path.wstring(), (static_cast<uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32)
        | data.ftLastWriteTime.dwLowDateTime, file.bfSize};
}

void Images(HWND hwnd, const disk::path& root) {
    using namespace pulse::ui;
    std::puts("[CONFIG] 512 generated 192x192 BMP files, fresh cache, 16 tiles/page, hidden D2D 96 DPI, "
        "1ms polling through EndDraw, no DWM present, host memory excludes preview processes");
    std::vector<Image> images;
    for (unsigned id = 0; id < 512; ++id) images.push_back(WriteImage(root, id));
    Compositor compositor;
    Require(compositor.Init(hwnd), "compositor initialization failed");
    auto* dc = compositor.Dc();
    dc->SetDpi(96, 96);
    ThumbnailCache cache;
    cache.SetNotifyWindow(hwnd);
    Resources("before_browse");
    auto paint = [&](size_t page) {
        ThumbnailCache::FrameScope frame(cache);
        dc->BeginDraw();
        dc->Clear();
        size_t ready = 0;
        for (size_t i = 0; i < 16; ++i) {
            const auto& image = images[page * 16 + i];
            const float x = 128 * static_cast<float>(i % 4), y = 128 * static_cast<float>(i / 4);
            auto result = cache.Draw(dc, {x, y, x + 128, y + 128}, image.path, FILE_ATTRIBUTE_ARCHIVE,
                128, 1, image.modified, image.bytes);
            if (result == PreviewDrawResult::Bitmap) ++ready;
        }
        Require(SUCCEEDED(dc->EndDraw()), "thumbnail draw failed");
        return ready;
    };
    std::vector<double> pages, redraw;
    for (size_t page = 0; page < images.size() / 16; ++page) {
        const auto start = Clock::now();
        while (paint(page) != 16) {
            Require(Milliseconds(start) < 15000, "incomplete thumbnail page");
            Pump(1);
        }
        pages.push_back(Milliseconds(start));
        std::printf("[SAMPLE] page=%zu all_ready_ms=%.4f cache_KiB=%zu\n",
            page + 1, pages.back(), ThumbnailImageBudget().Bytes() / 1024);
    }
    Resources("last_page");
    const auto before = ThumbnailImageBudget().Bytes();
    const auto idle = Clock::now();
    while (Milliseconds(idle) < 31500) Pump(100);
    const auto after = ThumbnailImageBudget().Bytes();
    std::printf("[IDLE] elapsed_ms=%.1f cache_before_KiB=%zu cache_after_KiB=%zu\n",
        Milliseconds(idle), before / 1024, after / 1024);
    Resources("idle");
    Require(after > 0 && after < before, "idle cache did not shrink");
    for (int sample = 1; sample <= 20; ++sample) {
        const auto start = Clock::now();
        Require(paint(images.size() / 16 - 1) == 16, "idle lost visible thumbnails");
        redraw.push_back(Milliseconds(start));
        std::printf("[SAMPLE] id=%d cached_redraw_ms=%.4f\n", sample, redraw.back());
    }
    Report("all_16_thumbnails_drawn", pages);
    Report("cached_redraw_after_idle", redraw);
}

void CopyDuringIndex(HWND hwnd, const disk::path& root) {
    using namespace pulse::ops;
    std::puts("[CONFIG] 20 copies of 4MiB to distinct directories, OS cache retained, 100000 generated "
        "MFT records/rebuild, same-process index + OpsManager, no live volume scan, service or shell memory");
    pulse::index::SetMachineIndexScope(false);
    pulse::index::SetActiveIndexDirectory(root.wstring());
    const auto source = root / L"payload.bin";
    std::vector<char> payload(4 * 1024 * 1024);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<char>(i % 127);
    std::ofstream output(source, std::ios::binary);
    output.write(payload.data(), static_cast<std::streamsize>(payload.size()));
    output.close();
    Require(output.good(), "copy fixture write failed");
    std::vector<char> readback(payload.size());
    OpsManager manager;
    manager.SetUiWindow(hwnd);
    manager.SetJournalPath((root / L"operations.json").wstring());
    manager.Start([hwnd] { PostMessageW(hwnd, WM_APP + 72, 0, 0); });
    Resources("before_copy");
    std::vector<double> submit, copy, rebuild;
    for (int sample = 1; sample <= 20; ++sample) {
        const auto dest = root / std::to_wstring(sample);
        Require(disk::create_directory(dest), "copy destination not fresh");
        OpRequest request;
        request.sources.push_back(source.wstring());
        request.dest_dir = dest.wstring();
        const auto previous = manager.Status().completed_ops;
        std::promise<Clock::time_point> signal;
        auto started = signal.get_future();
        auto worker = std::async(std::launch::async, pulse::index::EngineTestAccess::Rebuild,
            (root / L"fixture.idx").wstring(), std::move(signal));
        const auto indexing = started.get();
        const auto start = Clock::now();
        const auto task = manager.Submit(std::move(request));
        const auto queued = Clock::now();
        Require(task != 0, "copy submission failed");
        // The UI observes completion before the worker clears its internal in-flight flag.
        while (manager.Status().completed_ops <= previous) {
            if (Milliseconds(start) > 30000) {
                manager.CancelCurrent();
                throw std::runtime_error("copy timeout");
            }
            Pump(5);
        }
        const auto done = Clock::now();
        const auto status = manager.Status();
        if (status.task_id != task || status.phase != OpPhase::Completed) {
            std::printf("[DIAG] phase=%d hr=%08lX\n", static_cast<int>(status.phase),
                static_cast<unsigned long>(status.failure_hr));
            throw std::runtime_error("copy did not succeed");
        }
        if (sample == 1) Resources("copy_done");
        const auto published = worker.get();
        Require(queued < published, "submission did not overlap index rebuild");
        while (manager.HasPendingFileOperations()) {
            Require(Milliseconds(done) < 30000, "copy worker did not drain");
            Pump(5);
        }
        const auto file = dest / source.filename();
        std::ifstream input(file, std::ios::binary);
        input.read(readback.data(), static_cast<std::streamsize>(readback.size()));
        Require(input.good() && disk::file_size(file) == payload.size() && readback == payload,
            "copy verification failed");
        submit.push_back(Milliseconds(start, queued));
        copy.push_back(Milliseconds(start, done));
        rebuild.push_back(Milliseconds(indexing, published));
        std::printf("[SAMPLE] id=%d submit_ms=%.4f copy_ms=%.4f rebuild_ms=%.4f overlap_ms=%.4f\n",
            sample, submit.back(), copy.back(), rebuild.back(), Milliseconds(start, (std::min)(published, done)));
    }
    Resources("after_copies");
    Report("copy_submit", submit);
    Report("copy_completion", copy);
    Report("index_rebuild", rebuild);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc != 2) return 2;
    const std::wstring_view mode(argv[1]);
    if (mode != L"--images" && mode != L"--copy-index") return 2;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 2;
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
        0, 0, 512, 512, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    int result = 0;
    try {
        const auto root = disk::absolute(L"bench_data") / (L"resource-latency-" +
            std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
        Require(hwnd && root.native().size() + 32 < MAX_PATH && disk::create_directories(root),
            "cannot create hidden owner or isolated fixture");
        pulse::storage::OverrideDefaultRootForTesting(root.wstring());
        Require(SetEnvironmentVariableW(L"PULSE_TEST_THUMB_CACHE", (root / L"thumbs").c_str()) &&
            SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str()), "cannot isolate cache");
        if (mode == L"--images") Images(hwnd, root);
        else CopyDuringIndex(hwnd, root);
        disk::remove_all(root);
        std::puts("[PASS] resource latency and fixture cleanup");
    } catch (const std::exception& error) {
        std::printf("[FAIL] %s\n", error.what());
        result = 1;
    }
    if (hwnd) DestroyWindow(hwnd);
    CoUninitialize();
    return result;
}
