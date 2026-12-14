// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "../ops/clipboard_content.h"
#include "../ops/ops_manager.h"
#include "../app/paste_file_name.h"
#include "../common/localization.h"
#include <filesystem>
#include <fstream>
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <climits>
#include <cstdio>
#include <cstring>
#include <map>
#include <utility>

namespace {
using Bytes = std::vector<unsigned char>;
using Microsoft::WRL::ComPtr;
using Kind = pulse::ops::ClipboardContentKind;
int failures = 0;

void Check(bool ok, const char* label) {
    std::printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) ++failures;
}

// Only the five clipboard calls are replaced. Global memory, HBITMAP and WIC
// use the same Windows APIs as production, without opening the user clipboard.
struct Fixture {
    std::map<UINT, HANDLE> formats;
    DWORD sequence = 10;
    int opens = 0, reads = 0;
    bool open = false;
    bool change_on_probe = false, change_on_open = false, delayed = false, change_on_close = false;

    void Reset() {
        for (const auto& [id, handle] : formats) {
            if (!handle) continue;
            if (id == CF_BITMAP) DeleteObject(handle);
            else GlobalFree(handle);
        }
        formats.clear();
        ++sequence;
    }
    ~Fixture() { Reset(); }

    void Put(UINT id, const void* data, size_t size) {
        if (!size) {
            Check(false, "fixture has data");
            return;
        }
        auto block = GlobalAlloc(GMEM_MOVEABLE, size);
        auto* dest = GlobalLock(block);
        if (!dest) {
            if (block) GlobalFree(block);
            Check(false, "allocate fixture");
            return;
        }
        std::memset(dest, 0xee, GlobalSize(block));
        std::memcpy(dest, data, size);
        GlobalUnlock(block);
        formats[id] = block;
    }

    template<typename Header>
    void PutDib(UINT id, const Header& header, const Bytes& pixels) {
        Bytes dib(sizeof(header) + pixels.size());
        std::memcpy(dib.data(), &header, sizeof(header));
        if (!pixels.empty()) std::memcpy(dib.data() + sizeof(header), pixels.data(), pixels.size());
        Put(id, dib.data(), dib.size());
    }
} fixture;

void CheckPasteAsFile() {
    using namespace pulse;
    using namespace pulse::ops;
    using Kind = ClipboardContentKind;
    using app::PasteFileName;
    Check(PasteFileName(L"笔记", Kind::Text) == L"笔记.txt" &&
        PasteFileName(L"notes.md", Kind::Text) == L"notes.md" &&
        PasteFileName(L"图.1", Kind::Image) == L"图.1.png" &&
        PasteFileName(L"截图.PNG", Kind::Image) == L"截图.PNG",
        "infer file suffixes without duplicating explicit extensions");
    Check(PasteFileName(L"..\\escape", Kind::Image).empty() &&
        PasteFileName(L"NUL", Kind::Text).empty() && PasteFileName(L"x:stream", Kind::Image).empty() &&
        PasteFileName(std::wstring(251, L'a'), Kind::Text).size() == 255 &&
        PasteFileName(std::wstring(252, L'a'), Kind::Image).empty(),
        "validate leaf names including the inferred extension");

    namespace fsys = std::filesystem;
    const auto dir = fsys::absolute(fsys::path(L"bench_data") /
        (L"paste-file-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64())));
    if (!fsys::create_directories(dir)) { Check(false, "create unique paste fixture"); return; }
    const auto text = dir / L"笔记.txt", image = dir / L"截图.png", stale = dir / L"stale.txt";
    const auto read = [](const fsys::path& path) {
        std::ifstream file(path, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(file), {});
    };
    const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    OpsManager manager;
    manager.Start([event] { SetEvent(event); });
    const auto run_request = [&](OpRequest request) {
        const auto id = manager.Submit(std::move(request));
        const auto deadline = GetTickCount64() + 10000;
        while (id && GetTickCount64() < deadline) {
            const auto status = manager.Status();
            if (status.task_id == id && !status.active && status.phase != OpPhase::Queued) return status;
            WaitForSingleObject(event, 100);
        }
        Check(false, "clipboard operation completed before timeout");
        return OpStatus{};
    };
    const auto submit = [&](const fsys::path& path, ClipboardContent content, std::shared_ptr<const NameInput> input = {}) {
        OpRequest request;
        request.type = OpType::PasteAsFile;
        request.sources = {path.wstring()};
        request.clipboard_content = content;
        request.name_input = std::move(input);
        return run_request(std::move(request));
    };
    constexpr wchar_t initial[] = L"测试\r\n📝";
    fixture.Put(CF_UNICODETEXT, initial, sizeof(initial));
    const auto original = QueryClipboardContent();
    const auto saved = submit(text, original);
    const auto done = manager.DrainCompletions();
    const auto bytes = read(text);
    Check(saved.phase == OpPhase::Completed && bytes == "测试\r\n📝" &&
        done.size() == 1 && done.front().sources == std::vector<std::wstring>{text.wstring()} &&
        fixture.sequence == original.sequence, "save exact UTF-8 bytes and reveal the file without clearing the clipboard");
    OpsManager restored;
    Check(manager.CanUndo() && restored.UndoFromJson(manager.UndoToJson()) && restored.CanUndo(),
        "created clipboard file has an identity-checked undo entry");
    fixture.Reset();
    constexpr wchar_t replacement[] = L"replacement";
    fixture.Put(CF_UNICODETEXT, replacement, sizeof(replacement));
    const auto changed = submit(stale, original);
    Check(changed.phase == OpPhase::Failed && changed.failure_hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) &&
        !fsys::exists(stale), "clipboard replacement while naming cannot create a file from unrelated data");
    const auto input = std::make_shared<NameInput>(NameInput{42, 3, dir.wstring(), L"笔记"});
    const auto duplicate = submit(text, QueryClipboardContent(), input);
    Check(duplicate.phase == OpPhase::Failed && duplicate.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_EXISTS) &&
        read(text) == bytes && manager.DrainCompletions().empty(), "a collision does not alter the original file or signal success");
    const auto retry = manager.TakeNameConflict();
    Check(retry && retry->task_id == duplicate.task_id && !manager.TakeNameConflict() &&
        retry->request.name_input && retry->request.name_input->text == L"笔记" &&
        retry->request.name_input->retry_anchor.Valid() && retry->request.name_input->origin == 42 &&
        retry->request.clipboard_content.sequence == fixture.sequence, "conflict retains one original input and clipboard version");
    const auto second = dir / L"已有.md", corrected = dir / L"修改.md";
    std::ofstream(second) << "other";
    if (retry && retry->request.name_input) {
        auto next = std::make_shared<NameInput>(*retry->request.name_input);
        auto reused = std::make_shared<NameInput>(*next);
        ++reused->retry_anchor.created.dwLowDateTime;
        const auto changed_parent = submit(stale, retry->request.clipboard_content, reused);
        Check(changed_parent.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) && !fsys::exists(stale),
            "the same directory ID with a changed creation time cannot authorize a retry");
        next->text = second.filename().wstring();
        const auto again = submit(second, retry->request.clipboard_content, next);
        const auto another = manager.TakeNameConflict();
        Check(another && another->task_id == again.task_id && another->request.name_input &&
            another->request.name_input->text == next->text && read(second) == "other" && read(text) == bytes,
            "a second collision retains the revised name and preserves both old files");
        if (another && another->request.name_input) {
            auto final_input = std::make_shared<NameInput>(*another->request.name_input);
            final_input->text = corrected.filename().wstring();
            const auto success = submit(corrected, another->request.clipboard_content, final_input);
            Check(success.phase == OpPhase::Completed && read(corrected) == "replacement" &&
                manager.DrainCompletions().size() == 1 && !manager.TakeNameConflict(),
                "only the corrected file is written and revealed");
        }
        fixture.Reset();
        fixture.Put(CF_UNICODETEXT, initial, sizeof(initial));
        const auto abandoned = submit(stale, retry->request.clipboard_content, next);
        Check(abandoned.failure_hr == HRESULT_FROM_WIN32(ERROR_CANCELLED) && !fsys::exists(stale) &&
            !manager.TakeNameConflict(), "retry refuses newer clipboard contents");
        const auto elsewhere = dir / L"different";
        fsys::create_directory(elsewhere);
        const auto wrong = submit(elsewhere / L"wrong.txt", QueryClipboardContent(), next);
        Check(wrong.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) && fsys::is_empty(elsewhere),
            "retry refuses a different destination directory");
        fsys::remove(elsewhere);
    }
    const auto target = dir / L"retry-parent", displaced = dir / L"retry-parent-original";
    if (fsys::create_directory(target)) {
        std::ofstream(target / L"taken.txt") << "original child";
        const auto collision = submit(target / L"taken.txt", QueryClipboardContent(),
            std::make_shared<NameInput>(NameInput{42, 3, target.wstring(), L"taken"}));
        auto pending = manager.TakeNameConflict();
        Check(IsNameCollision(collision.failure_hr) && pending && pending->task_id == collision.task_id &&
            pending->request.name_input && pending->request.name_input->retry_anchor.Valid(),
            "capture the child directory at the original collision");
        if (pending && pending->request.name_input) {
            fsys::rename(target, displaced);
            fsys::create_directory(target);
            std::ofstream(target / L"taken.txt") << "replacement child";
            auto edited = std::make_shared<NameInput>(*pending->request.name_input);
            Check(edited->retry_anchor.Matches(NameRetryAnchor::Directory(displaced.wstring())) &&
                !edited->retry_anchor.Matches(NameRetryAnchor::Directory(target.wstring())),
                "the original directory moved and a different directory now occupies the same path");
            edited->text = L"corrected";
            pending->request.sources = {(target / PasteFileName(edited->text, Kind::Text)).wstring()};
            pending->request.name_input = std::move(edited);
            const auto rejected = run_request(std::move(pending->request));
            Check(rejected.phase == OpPhase::Failed && rejected.failure_hr == HRESULT_FROM_WIN32(ERROR_FILE_INVALID) &&
                !manager.TakeNameConflict() && manager.DrainCompletions().empty() &&
                read(displaced / L"taken.txt") == "original child" && read(target / L"taken.txt") == "replacement child" &&
                !fsys::exists(displaced / L"corrected.txt") && !fsys::exists(target / L"corrected.txt") &&
                read(text) == bytes && read(second) == "other",
                "retry rejects a replaced parent at the same path and leaves both directories unchanged");
            fsys::remove(displaced / L"corrected.txt");
            fsys::remove(displaced / L"taken.txt");
            Check(fsys::remove(displaced), "clean the displaced child directory");
        }
        fsys::remove(target / L"corrected.txt");
        fsys::remove(target / L"taken.txt");
        Check(fsys::remove(target), "clean the retry child directory");
    } else Check(false, "create a separate directory for same-path replacement");
    const DWORD pixel = 0x00AB2317;
    fixture.Reset();
    fixture.formats[CF_BITMAP] = CreateBitmap(1, 1, 1, 32, &pixel);
    const auto content = QueryClipboardContent();
    const auto png = submit(image, content);
    Check(content.kind == Kind::Image && png.phase == OpPhase::Completed &&
        read(image).starts_with("\x89PNG\r\n\x1a\n"), "bitmap on the fixture clipboard saves as PNG through the worker");
    manager.Stop();
    CloseHandle(event);
    fixture.Reset();
    for (const auto& path : {text, image, stale, second, corrected}) fsys::remove(path);
    Check(fsys::remove(dir), "remove the isolated clipboard file fixture");
}

Bytes Pixels(Bytes& png, UINT width, UINT height) {
    if (png.empty()) return {};
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapSource> converted;
    UINT w = 0, h = 0;
    Bytes pixels(width * height * 4);
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        FAILED(factory->CreateStream(&stream)) ||
        FAILED(stream->InitializeFromMemory(png.data(), static_cast<DWORD>(png.size()))) ||
        FAILED(CoCreateInstance(CLSID_WICPngDecoder, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder))) ||
        FAILED(decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand)) ||
        FAILED(decoder->GetFrame(0, &frame)) || FAILED(frame->GetSize(&w, &h)) ||
        w != width || h != height ||
        FAILED(WICConvertBitmapSource(GUID_WICPixelFormat32bppBGRA, frame.Get(), &converted)) ||
        FAILED(converted->CopyPixels(nullptr, w * 4, static_cast<UINT>(pixels.size()), pixels.data())))
        return {};
    return pixels;
}
} // namespace

namespace pulse::ops::clipboard_content_test {
DWORD Sequence() { return fixture.sequence; }
bool Open() {
    ++fixture.opens;
    if (std::exchange(fixture.change_on_open, false)) ++fixture.sequence;
    return !std::exchange(fixture.open, true);
}
void Close() {
    fixture.open = false;
    if (std::exchange(fixture.change_on_close, false)) ++fixture.sequence;
}
bool Has(UINT format) {
    if (std::exchange(fixture.change_on_probe, false)) ++fixture.sequence;
    return fixture.formats.contains(format);
}
HANDLE Get(UINT format) {
    ++fixture.reads;
    if (std::exchange(fixture.delayed, false)) ++fixture.sequence;
    return fixture.open && Has(format) ? fixture.formats.at(format) : nullptr;
}
} // namespace pulse::ops::clipboard_content_test

int wmain(int argc, wchar_t** argv) {
    using namespace pulse::ops;
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return 2;
    if (argc == 2 && wcscmp(argv[1], L"--name-retry") == 0) {
        pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
        CheckPasteAsFile();
        CoUninitialize();
        return failures ? 1 : 0;
    }
    constexpr auto cancelled = HRESULT_FROM_WIN32(ERROR_CANCELLED);
    constexpr wchar_t text[] = L"A\u4e2d\U0001F600\r\n\0ignored";
    Bytes bytes{1};
    const auto read = [&] { return ReadClipboardContent(QueryClipboardContent(), bytes); };
    Check(read() == DV_E_FORMATETC && bytes.empty(), "empty clipboard clears prior output");
    fixture.Put(CF_UNICODETEXT, text, sizeof(text));
    const auto first = QueryClipboardContent();
    Check(first.kind == Kind::Text && first.sequence == fixture.sequence && !fixture.opens && !fixture.reads,
          "format probe never opens the clipboard or requests data");
    fixture.change_on_probe = true;
    Check(QueryClipboardContent().kind == Kind::None, "discard a probe racing with clipboard replacement");
    Check(ReadClipboardContent(first, bytes) == cancelled && !fixture.opens && !fixture.reads,
          "stale clipboard rejected before opening");
    fixture.change_on_open = true;
    Check(read() == cancelled && !fixture.reads && !fixture.open, "recheck sequence under the clipboard lock");
    fixture.delayed = true;
    Check(read() == S_OK && bytes == Bytes{'A', 0xe4, 0xb8, 0xad, 0xf0, 0x9f, 0x98, 0x80, '\r', '\n'},
          "delayed Unicode text preserves line endings and non-BMP characters without BOM or trailing data");
    fixture.change_on_close = true;
    Check(read() == cancelled && bytes.empty() && !fixture.open, "replacement after capture discards output");
    for (const UINT id : {static_cast<UINT>(CF_HDROP), RegisterClipboardFormatW(L"Shell IDList Array"),
                          RegisterClipboardFormatW(L"FileGroupDescriptorW"),
                          RegisterClipboardFormatW(L"FileGroupDescriptor")}) {
        fixture.formats[id] = nullptr;
        Check(QueryClipboardContent().kind == Kind::None &&
              ReadClipboardContent({Kind::Text, fixture.sequence}, bytes) == DV_E_FORMATETC,
              "file clipboard suppresses its incidental text representation");
        fixture.formats.erase(id);
    }
    fixture.Reset();
    constexpr wchar_t unterminated[] = {L'x'};
    fixture.Put(CF_UNICODETEXT, unterminated, sizeof(unterminated));
    Check(FAILED(read()) && bytes.empty(), "reject text without a terminator inside the allocation");
    fixture.Reset();
    constexpr wchar_t invalid[] = {0xd800, 0};
    fixture.Put(CF_UNICODETEXT, invalid, sizeof(invalid));
    Check(read() == HRESULT_FROM_WIN32(ERROR_NO_UNICODE_TRANSLATION) && bytes.empty(), "reject unpaired surrogate");
    fixture.Reset();

    BITMAPINFOHEADER dib{};
    dib.biSize = sizeof(dib);
    dib.biWidth = 1;
    dib.biHeight = 2;
    dib.biPlanes = 1;
    dib.biBitCount = 24;
    const Bytes rows{0, 0, 255, 0, 0, 255, 0, 0};
    const Bytes colors{0, 255, 0, 255, 0, 0, 255, 255};
    fixture.PutDib(CF_DIB, dib, rows);
    fixture.Put(CF_UNICODETEXT, text, sizeof(text));
    Check(QueryClipboardContent().kind == Kind::Image && read() == S_OK && Pixels(bytes, 1, 2) == colors,
          "image wins over text and bottom-up DIB scanlines are unpadded and oriented correctly");
    const Bytes png = bytes;
    fixture.Reset();

    BITMAPV5HEADER v5{};
    v5.bV5Size = sizeof(v5);
    v5.bV5Width = 1;
    v5.bV5Height = -1;
    v5.bV5Planes = 1;
    v5.bV5BitCount = 32;
    v5.bV5Compression = BI_BITFIELDS;
    v5.bV5RedMask = 0x00ff0000;
    v5.bV5GreenMask = 0x0000ff00;
    v5.bV5BlueMask = 0x000000ff;
    v5.bV5AlphaMask = 0xff000000;
    v5.bV5CSType = LCS_sRGB;
    const Bytes alpha{15, 64, 127, 128};
    fixture.PutDib(CF_DIBV5, v5, alpha);
    fixture.PutDib(CF_DIB, dib, rows);
    Check(read() == S_OK && Pixels(bytes, 1, 1) == alpha, "top-down DIBV5 preserves alpha ahead of DIB");
    const auto png_format = RegisterClipboardFormatW(L"PNG");
    fixture.Put(png_format, png.data(), png.size());
    Check(read() == S_OK && Pixels(bytes, 1, 2) == colors, "registered PNG wins over both DIB formats");
    fixture.Reset();
    fixture.Put(RegisterClipboardFormatW(L"image/png"), png.data(), png.size());
    Check(read() == S_OK && Pixels(bytes, 1, 2) == colors, "MIME PNG round trip");
    fixture.Reset();

    fixture.Put(png_format, text, sizeof(text));
    fixture.Put(CF_UNICODETEXT, text, sizeof(text));
    Check(FAILED(read()) && bytes.empty(), "invalid image cannot silently become a text file");
    fixture.PutDib(CF_DIB, dib, rows);
    Check(read() == S_OK && Pixels(bytes, 1, 2) == colors, "corrupt PNG falls back to a valid DIB");
    fixture.Reset();
    fixture.PutDib(CF_DIB, dib, {});
    Check(FAILED(read()) && bytes.empty(), "truncated DIB rejected before decoding");
    fixture.Reset();
    dib.biWidth = dib.biHeight = 16384;
    fixture.PutDib(CF_DIB, dib, {});
    Check(read() == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE) && bytes.empty(), "limit decoded pixel count");
    fixture.Reset();
    dib.biWidth = 1;
    dib.biHeight = LONG_MIN;
    fixture.PutDib(CF_DIB, dib, {});
    Check(read() == HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE) && bytes.empty(), "reject extreme negative DIB height");
    fixture.Reset();
    const DWORD pixel = 0x00ff0000;
    fixture.formats[CF_BITMAP] = CreateBitmap(1, 1, 1, 32, &pixel);
    Check(read() == S_OK && Pixels(bytes, 1, 1) == Bytes{0, 0, 255, 255},
          "bitmap-only data produces an opaque PNG");
    fixture.Reset();
    Check(!fixture.open, "all clipboard locks released");
    pulse::l10n::Initialize(GetModuleHandleW(nullptr), L"zh-CN");
    CheckPasteAsFile();
    CoUninitialize();
    return failures ? 1 : 0;
}
