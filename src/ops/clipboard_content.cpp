// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

#include "clipboard_content.h"
#include <objbase.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>

namespace pulse::ops {
namespace {
using Microsoft::WRL::ComPtr;
using Kind = ClipboardContentKind;
using Bytes = std::vector<unsigned char>;

#ifdef PULSE_CLIPBOARD_CONTENT_TESTING
namespace clipboard = clipboard_content_test;
#else
namespace clipboard {
DWORD Sequence() { return GetClipboardSequenceNumber(); }
bool Open() { return OpenClipboard(nullptr) != FALSE; }
void Close() { CloseClipboard(); }
bool Has(UINT format) { return IsClipboardFormatAvailable(format) != FALSE; }
HANDLE Get(UINT format) { return GetClipboardData(format); }
}
#endif

constexpr HRESULT kStale = HRESULT_FROM_WIN32(ERROR_CANCELLED);
constexpr HRESULT kTooLarge = HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
constexpr HRESULT kInvalid = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
constexpr size_t kMaxTextBytes = 64u * 1024 * 1024;
constexpr size_t kMaxImageBytes = 256u * 1024 * 1024;

const auto& ImageFormats() {
    static const std::array<UINT, 5> formats{
        RegisterClipboardFormatW(L"PNG"), RegisterClipboardFormatW(L"image/png"),
        CF_DIBV5, CF_DIB, CF_BITMAP};
    return formats;
}

Kind AvailableKind() {
    for (const auto format : ImageFormats()) {
        if (format && clipboard::Has(format)) return Kind::Image;
    }
    if (!clipboard::Has(CF_UNICODETEXT)) return Kind::None;
    static const std::array<UINT, 4> files{
        CF_HDROP, RegisterClipboardFormatW(L"Shell IDList Array"),
        RegisterClipboardFormatW(L"FileGroupDescriptorW"), RegisterClipboardFormatW(L"FileGroupDescriptor")};
    for (const auto format : files) {
        if (format && clipboard::Has(format)) return Kind::None;
    }
    return Kind::Text;
}

HRESULT CheckDimensions(UINT width, UINT height) {
    if (!width || !height) return kInvalid;
    if (width > 32768 || height > 32768 || uint64_t{width} * height > kMaxImageBytes / 4)
        return kTooLarge;
    return S_OK;
}

struct Capture {
    std::wstring text;
    Bytes image;
    ComPtr<IWICBitmap> bitmap;
};

HRESULT CaptureData(UINT format, DWORD& sequence, IWICImagingFactory* factory, Capture& data) {
    if (!clipboard::Open()) return HRESULT_FROM_WIN32(ERROR_BUSY);
    struct CloseClipboardOnExit { ~CloseClipboardOnExit() { clipboard::Close(); } } close;
    if (clipboard::Sequence() != sequence) return kStale;
    HANDLE handle = clipboard::Get(format);
    // The current owner can advance the sequence when rendering a delayed
    // format. Another owner cannot replace the data until CloseClipboard.
    sequence = clipboard::Sequence();
    if (!sequence) return kStale;
    if (!handle) return DV_E_FORMATETC;
    if (format == CF_BITMAP) {
        BITMAP info{};
        if (!GetObjectW(handle, sizeof(info), &info) || info.bmWidth <= 0 || info.bmHeight <= 0)
            return kInvalid;
        const HRESULT hr = CheckDimensions(info.bmWidth, info.bmHeight);
        if (FAILED(hr)) return hr;
        return factory->CreateBitmapFromHBITMAP(static_cast<HBITMAP>(handle), nullptr,
                                                WICBitmapIgnoreAlpha, &data.bitmap);
    }
    const auto size = GlobalSize(handle);
    if (!size) return kInvalid;
    if (size > (format == CF_UNICODETEXT ? kMaxTextBytes : kMaxImageBytes)) return kTooLarge;
    const auto* raw = static_cast<const BYTE*>(GlobalLock(handle));
    if (!raw) return kInvalid;
    struct UnlockOnExit { HANDLE handle; ~UnlockOnExit() { GlobalUnlock(handle); } } unlock{handle};
    if (format == CF_UNICODETEXT) {
        const auto* text = reinterpret_cast<const wchar_t*>(raw);
        const auto* end = std::wmemchr(text, L'\0', size / sizeof(wchar_t));
        if (!end || text == end) return kInvalid;
        data.text.assign(text, end);
    } else {
        // A packed DIB lacks the BMP file header required by the WIC decoder.
        const size_t prefix = format == CF_DIB || format == CF_DIBV5 ? sizeof(BITMAPFILEHEADER) : 0;
        data.image.resize(prefix + size);
        std::memcpy(data.image.data() + prefix, raw, size);
    }
    return S_OK;
}

HRESULT EncodeText(const std::wstring& text, Bytes& bytes) {
    const auto length = static_cast<int>(text.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                                          nullptr, 0, nullptr, nullptr);
    if (!count) return HRESULT_FROM_WIN32(GetLastError());
    bytes.resize(count);
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length,
                             reinterpret_cast<char*>(bytes.data()), count, nullptr, nullptr))
        return HRESULT_FROM_WIN32(GetLastError());
    return S_OK;
}

HRESULT AddBitmapHeader(Bytes& image) {
    BITMAPFILEHEADER file{};
    BITMAPINFOHEADER info{};
    if (image.size() < sizeof(file) + sizeof(info)) return kInvalid;
    std::memcpy(&info, image.data() + sizeof(file), sizeof(info));
    if ((info.biSize != sizeof(info) && info.biSize != sizeof(BITMAPV4HEADER) &&
         info.biSize != sizeof(BITMAPV5HEADER)) || info.biPlanes != 1 || info.biWidth <= 0)
        return kInvalid;
    const auto height = static_cast<UINT>(std::abs(static_cast<int64_t>(info.biHeight)));
    const HRESULT hr = CheckDimensions(info.biWidth, height);
    if (FAILED(hr)) return hr;
    const auto bits = info.biBitCount;
    if (bits != 1 && bits != 4 && bits != 8 && bits != 16 && bits != 24 && bits != 32) return kInvalid;
    const bool masks = info.biCompression == BI_BITFIELDS;
    if (info.biCompression != BI_RGB && !(masks && (bits == 16 || bits == 32))) return kInvalid;
    const DWORD colors = info.biClrUsed ? info.biClrUsed : (bits <= 8 ? 1u << bits : 0);
    if (bits <= 8 && colors > (1u << bits)) return kInvalid;
    const size_t offset = sizeof(file) + info.biSize + colors * sizeof(RGBQUAD) +
                          (masks && info.biSize == sizeof(info) ? 3 * sizeof(DWORD) : 0);
    const size_t stride = ((static_cast<size_t>(info.biWidth) * bits + 31) / 32) * 4;
    if (offset > image.size() || stride * height > image.size() - offset) return kInvalid;
    // For uncompressed DIBs the row layout determines the size. Never pass an
    // unchecked biSizeImage hint from the provider to the decoder.
    info.biSizeImage = static_cast<DWORD>(stride * height);
    std::memcpy(image.data() + sizeof(file), &info, sizeof(info));
    if (info.biSize == sizeof(BITMAPV5HEADER)) {
        // Never let a clipboard-supplied profile reference an external file.
        BITMAPV5HEADER v5{};
        std::memcpy(&v5, image.data() + sizeof(file), sizeof(v5));
        v5.bV5CSType = LCS_sRGB;
        v5.bV5ProfileData = v5.bV5ProfileSize = 0;
        std::memcpy(image.data() + sizeof(file), &v5, sizeof(v5));
    }
    file.bfType = 0x4d42;
    file.bfSize = static_cast<DWORD>(offset + info.biSizeImage);
    file.bfOffBits = static_cast<DWORD>(offset);
    std::memcpy(image.data(), &file, sizeof(file));
    image.resize(file.bfSize);
    return S_OK;
}

HRESULT EncodePng(IWICImagingFactory* factory, IWICBitmapSource* source, Bytes& bytes) {
    UINT width = 0, height = 0;
    HRESULT hr = source->GetSize(&width, &height);
    if (FAILED(hr)) return hr;
    hr = CheckDimensions(width, height);
    if (FAILED(hr)) return hr;
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IWICBitmapSource> converted;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (SUCCEEDED(hr)) hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, nullptr);
    if (SUCCEEDED(hr)) hr = frame->Initialize(nullptr);
    if (SUCCEEDED(hr)) hr = frame->SetSize(width, height);
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr)) hr = WICConvertBitmapSource(format, source, &converted);
    if (SUCCEEDED(hr)) hr = frame->WriteSource(converted.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    STATSTG stat{};
    if (SUCCEEDED(hr)) hr = stream->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr)) return hr;
    if (!stat.cbSize.QuadPart) return kInvalid;
    if (stat.cbSize.QuadPart > kMaxImageBytes) return kTooLarge;
    hr = stream->Seek({}, STREAM_SEEK_SET, nullptr);
    if (FAILED(hr)) return hr;
    bytes.resize(stat.cbSize.LowPart);
    ULONG copied = 0;
    hr = stream->Read(bytes.data(), stat.cbSize.LowPart, &copied);
    if (FAILED(hr)) return hr;
    return copied == stat.cbSize.LowPart ? S_OK : STG_E_READFAULT;
}

HRESULT EncodeImage(IWICImagingFactory* factory, UINT format, Capture& data, Bytes& bytes) {
    if (data.bitmap) return EncodePng(factory, data.bitmap.Get(), bytes);
    const bool dib = format == CF_DIB || format == CF_DIBV5;
    HRESULT hr = dib ? AddBitmapHeader(data.image) : S_OK;
    if (FAILED(hr)) return hr;
    // Decode only the requested Windows format. Re-encoding drops allocator
    // padding and verifies pixel data even for an advertised PNG.
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    hr = factory->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromMemory(data.image.data(), static_cast<DWORD>(data.image.size()));
    if (SUCCEEDED(hr)) hr = CoCreateInstance(dib ? CLSID_WICBmpDecoder : CLSID_WICPngDecoder,
        nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&decoder));
    if (SUCCEEDED(hr)) hr = decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    return FAILED(hr) ? hr : EncodePng(factory, frame.Get(), bytes);
}
} // namespace

ClipboardContent QueryClipboardContent() {
    const DWORD sequence = clipboard::Sequence();
    const auto kind = AvailableKind();
    if (!sequence || sequence != clipboard::Sequence() || kind == Kind::None) return {};
    return {kind, sequence};
}

HRESULT ReadClipboardContent(ClipboardContent expected, std::vector<unsigned char>& bytes) {
    bytes.clear();
    if (expected.kind == Kind::None) return DV_E_FORMATETC;
    if (!expected.sequence || expected.sequence != clipboard::Sequence()) return kStale;
    const auto kind = AvailableKind();
    if (expected.sequence != clipboard::Sequence()) return kStale;
    if (expected.kind != kind) return DV_E_FORMATETC;
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = DV_E_FORMATETC;
    if (expected.kind == Kind::Image) {
        hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(hr)) return hr;
    }
    try {
        auto read = [&](UINT format) {
            Capture data;
            HRESULT result = CaptureData(format, expected.sequence, factory.Get(), data);
            if (expected.sequence != clipboard::Sequence()) return kStale;
            if (FAILED(result)) return result;
            return format == CF_UNICODETEXT ? EncodeText(data.text, bytes)
                                            : EncodeImage(factory.Get(), format, data, bytes);
        };
        if (expected.kind == Kind::Text) {
            hr = read(CF_UNICODETEXT);
        } else {
            hr = DV_E_FORMATETC;
            for (const auto format : ImageFormats()) {
                if (!format || !clipboard::Has(format)) continue;
                hr = read(format);
                if (SUCCEEDED(hr) || hr == kStale || hr == kTooLarge || hr == E_OUTOFMEMORY) break;
            }
        }
    } catch (const std::bad_alloc&) {
        hr = E_OUTOFMEMORY;
    }
    if (expected.sequence != clipboard::Sequence()) hr = kStale;
    if (FAILED(hr)) bytes.clear();
    return hr;
}

} // namespace pulse::ops
