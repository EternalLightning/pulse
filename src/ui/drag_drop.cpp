// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// drag_drop.cpp — See drag_drop.h for the contract.
#include "drag_drop.h"
#include "../ipc/shell_query_client.h"
#include "../ops/clipboard.h"
#include "../common/path_utils.h"
#include "../fs/drive_kind.h"
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <thread>
#include <vector>
#include <wrl/client.h>

namespace pulse::ui {

struct ShellIdListState {
    std::atomic<HGLOBAL> data = nullptr;
    ~ShellIdListState() {
        if (HGLOBAL value = data.load()) GlobalFree(value);
    }
};

namespace {

HRESULT CopyVirtualDrop(HWND owner, IDataObject* data, const std::wstring& destination) {
    IStream* marshaled = nullptr;
    HRESULT result = CoMarshalInterThreadInterfaceInStream(IID_IDataObject, data, &marshaled);
    if (FAILED(result)) return result;
    HANDLE finished = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!finished) {
        const auto error = GetLastError();
        CoReleaseMarshalData(marshaled); marshaled->Release();
        return HRESULT_FROM_WIN32(error);
    }
    std::atomic_bool cancelled = false;
    bool consumed = false;
    std::thread worker;
    try {
        worker = std::thread([&] {
            const HRESULT initialized = OleInitialize(nullptr);
            result = initialized;
            if (SUCCEEDED(initialized)) {
                Microsoft::WRL::ComPtr<IDataObject> source;
                consumed = true;
                result = CoGetInterfaceAndReleaseStream(marshaled, IID_PPV_ARGS(&source));
                if (SUCCEEDED(result)) {
                    try {
                        result = ops::PasteShellData(source.Get(), destination, DROPEFFECT_COPY, &cancelled);
                    } catch (...) { result = E_FAIL; }
                }
                source.Reset();
                OleUninitialize();
            }
            SetEvent(finished);
        });
    } catch (...) {
        CoReleaseMarshalData(marshaled); marshaled->Release(); CloseHandle(finished);
        return E_OUTOFMEMORY;
    }
    // Keep the OLE source alive until completion. Pump COM and window messages
    // so external providers, paint, Escape and owner shutdown remain responsive.
    while (WaitForSingleObject(finished, 0) != WAIT_OBJECT_0) {
        if ((owner && !IsWindow(owner)) || (GetAsyncKeyState(VK_ESCAPE) & 0x8000))
            cancelled.store(true);
        DWORD index = 0;
        CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES,
            50, 1, &finished, &index);
    }
    worker.join();
    if (!consumed) { CoReleaseMarshalData(marshaled); marshaled->Release(); }
    CloseHandle(finished);
    return result;
}

bool VirtualCopyAllowed(DWORD keys, DWORD allowed) {
    return (allowed & DROPEFFECT_COPY) && !(keys & (MK_SHIFT | 0x20u));
}

HGLOBAL BuildShellIdList(const std::vector<std::wstring>& paths);
std::atomic_bool shell_worker_busy = false;
using ShellIdListRenderer = HGLOBAL (*)(const std::vector<std::wstring>&);
#ifdef PULSE_DRAG_DROP_TESTING
ShellIdListRenderer shell_renderer = BuildShellIdList;
#endif

std::shared_ptr<ShellIdListState> PrepareShellIdList(const std::vector<std::wstring>& paths) {
    auto state = std::make_shared<ShellIdListState>();
    // Keep preparation bounded to one worker; optional Shell data arrives
    // asynchronously, while every drag continues to offer HDROP immediately.
    if (paths.empty() || shell_worker_busy.exchange(true)) return state;
#ifdef PULSE_DRAG_DROP_TESTING
    const auto renderer = shell_renderer;
#else
    const auto renderer = BuildShellIdList;
#endif
    try {
        std::thread([state, paths, renderer] {
            const HRESULT initialized = OleInitialize(nullptr);
            if (SUCCEEDED(initialized)) {
                try {
                    state->data.store(renderer(paths));
                } catch (...) {
                    // Shell formats are optional; the paths remain available.
                }
                OleUninitialize();
            }
            shell_worker_busy.store(false);
        }).detach();
    } catch (...) {
        shell_worker_busy.store(false);
    }
    return state;
}

UINT PreferredEffectFormat() {
    static UINT fmt = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    return fmt;
}

UINT PerformedEffectFormat() {
    static UINT fmt = RegisterClipboardFormatW(CFSTR_PERFORMEDDROPEFFECT);
    return fmt;
}

UINT FileNameWFormat() {
    static UINT fmt = RegisterClipboardFormatW(CFSTR_FILENAMEW);
    return fmt;
}

UINT FileNameFormat() {
    static UINT fmt = RegisterClipboardFormatW(CFSTR_FILENAME);
    return fmt;
}

UINT ShellIdListFormat() {
    static UINT fmt = RegisterClipboardFormatW(CFSTR_SHELLIDLIST);
    return fmt;
}

DWORD ReadDwordFormat(IDataObject* obj, CLIPFORMAT format) {
    if (!obj) return 0;
    FORMATETC fmt{ format, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium{};
    if (FAILED(obj->GetData(&fmt, &medium))) return 0;
    if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal ||
        GlobalSize(medium.hGlobal) < sizeof(DWORD)) {
        ReleaseStgMedium(&medium);
        return 0;
    }
    DWORD value = 0;
    if (DWORD* p = static_cast<DWORD*>(GlobalLock(medium.hGlobal))) {
        value = *p;
        GlobalUnlock(medium.hGlobal);
    }
    ReleaseStgMedium(&medium);
    return value;
}

} // namespace

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------
std::wstring VolumeRoot(const std::wstring& path) {
    std::wstring p = pulse::path::StripExtendedPathPrefix(path);
    if (p.size() >= 3 && std::iswalpha(p[0]) && p[1] == L':') return p.substr(0, 3);
    if (p.size() >= 5 && p[0] == L'\\' && p[1] == L'\\') {
        auto s3 = p.find(L'\\', 2);
        if (s3 == std::wstring::npos || s3 + 1 >= p.size()) return L"";
        auto s4 = p.find(L'\\', s3 + 1);
        return p.substr(0, s4); // \\server\share
    }
    return L"";
}

DWORD ComputeDropEffect(DWORD key_state, bool confirmed_same_volume, DWORD allowed,
                        DWORD preferred_effect) {
    const bool ctrl = (key_state & MK_CONTROL) != 0;
    const bool shift = (key_state & MK_SHIFT) != 0;
    DWORD want;
    if (ctrl && !shift) {
        want = DROPEFFECT_COPY;
    } else if (shift && !ctrl) {
        want = DROPEFFECT_MOVE;
    } else if (ctrl && shift) {
        want = DROPEFFECT_LINK;
    } else {
        const DWORD preferred = preferred_effect & (DROPEFFECT_COPY | DROPEFFECT_MOVE);
        if (preferred == DROPEFFECT_COPY || preferred == DROPEFFECT_MOVE) {
            want = preferred;
        } else if (!preferred && (preferred_effect & DROPEFFECT_LINK) && (allowed & DROPEFFECT_LINK)) {
            want = DROPEFFECT_LINK;
        } else {
            want = confirmed_same_volume ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        }
    }
    if (want & allowed) return want;
    // Fall back to whatever the source allows.
    if (allowed & DROPEFFECT_COPY) return DROPEFFECT_COPY;
    if (allowed & DROPEFFECT_MOVE) return DROPEFFECT_MOVE;
    if (allowed & DROPEFFECT_LINK) return DROPEFFECT_LINK;
    return DROPEFFECT_NONE;
}

bool OnLocalDropDevice(std::wstring_view device, std::wstring_view resolved_path) {
    return device.starts_with(L"\\Device\\HarddiskVolume") && resolved_path.size() > device.size() &&
        resolved_path[device.size()] == L'\\' && resolved_path.starts_with(device);
}

std::wstring LocalDropVolume(const std::vector<std::wstring>& paths,
                             const std::function<bool()>& cancelled) {
    if (paths.empty()) return {};
    const auto drive = [](std::wstring_view path) {
        if (path.starts_with(L"\\\\?\\")) path.remove_prefix(4);
        return path.size() >= 3 && path[2] == L'\\' ? fs::DriveLetterOf(path) : wchar_t{};
    };
    const wchar_t letter = drive(paths.front());
    if (!letter || std::any_of(paths.begin(), paths.end(), [&](const auto& p) { return drive(p) != letter; }))
        return {};
    if ((cancelled && cancelled()) || fs::IsRemoteLikeDrive(paths.front())) return {};
    const wchar_t name[] = {letter, L':', 0};
    wchar_t device[512]{};
    if (!QueryDosDeviceW(name, device, ARRAYSIZE(device))) return {};
    // A matching drive letter is only a filter. A mounted folder or junction
    // can resolve to a different device even half way through the batch.
    std::wstring resolved(32768, L'\0');
    for (const auto& path : paths) {
        if (cancelled && cancelled()) return {};
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
        const auto handle = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return {};
        const auto n = GetFinalPathNameByHandleW(handle, resolved.data(), static_cast<DWORD>(resolved.size()),
            FILE_NAME_OPENED | VOLUME_NAME_NT);
        CloseHandle(handle);
        if (!n || n >= resolved.size() || !OnLocalDropDevice(device, {resolved.data(), n})) return {};
    }
    return device;
}

std::wstring FirstDroppableFolder(const std::vector<std::wstring>& sources,
                                  const std::function<bool()>& cancelled) {
    for (const auto& path : sources) {
        if (cancelled && cancelled()) return {};
        if (path.empty()) continue;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY))
            return path;
    }
    return {};
}

bool LooksLikeFolderShortcut(const std::wstring& path) {
    if (path.size() < 4) return false;
    return _wcsicmp(path.c_str() + (path.size() - 4), L".lnk") == 0;
}

// ---------------------------------------------------------------------------
// IDataObject inspection
// ---------------------------------------------------------------------------
bool ExtractHDropPaths(IDataObject* obj, std::vector<std::wstring>& out) {
    out.clear();
    if (!obj) return false;
    FORMATETC fmt{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium{};
    if (FAILED(obj->GetData(&fmt, &medium))) return false;
    const std::unique_ptr<STGMEDIUM, decltype(&ReleaseStgMedium)> release(&medium, ReleaseStgMedium);
    if (medium.tymed != TYMED_HGLOBAL || !medium.hGlobal) return false;
    HDROP hdrop = static_cast<HDROP>(medium.hGlobal);
    UINT count = DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        UINT len = DragQueryFileW(hdrop, i, nullptr, 0);
        std::wstring path(static_cast<size_t>(len) + 1, L'\0');
        const UINT copied = DragQueryFileW(hdrop, i, path.data(), len + 1);
        if (copied != len) continue;
        path.resize(len);
        out.push_back(std::move(path));
    }
    return !out.empty();
}

DWORD PreferredDropEffect(IDataObject* obj) {
    return ReadDwordFormat(obj, static_cast<CLIPFORMAT>(PreferredEffectFormat()));
}

// ---------------------------------------------------------------------------
// Format enumerator for FileDataObject.
// ---------------------------------------------------------------------------
namespace {

class FormatEnumerator final : public IEnumFORMATETC {
public:
    explicit FormatEnumerator(bool shell_id_list) : count_(shell_id_list ? 6 : 5) {}
    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumFORMATETC) {
            *out = static_cast<IEnumFORMATETC*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    IFACEMETHODIMP_(ULONG) Release() override {
        LONG r = --ref_;
        if (r == 0) delete this;
        return r;
    }
    IFACEMETHODIMP Next(ULONG count, FORMATETC* out, ULONG* fetched) override {
        ULONG n = 0;
        while (n < count && pos_ < count_) {
            out[n] = Format(pos_);
            ++pos_;
            ++n;
        }
        if (fetched) *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    IFACEMETHODIMP Skip(ULONG count) override {
        const ULONG remaining = pos_ < count_ ? count_ - pos_ : 0;
        ULONG skipped = (std::min)(count, remaining);
        pos_ += skipped;
        return skipped == count ? S_OK : S_FALSE;
    }
    IFACEMETHODIMP Reset() override { pos_ = 0; return S_OK; }
    IFACEMETHODIMP Clone(IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        auto* clone = new FormatEnumerator(count_ == 6);
        clone->pos_ = pos_;
        *out = clone;
        return S_OK;
    }

private:
    static FORMATETC Format(ULONG i) {
        FORMATETC f{};
        f.dwAspect = DVASPECT_CONTENT;
        f.lindex = -1;
        f.tymed = TYMED_HGLOBAL;
        switch (i) {
        case 0: f.cfFormat = CF_HDROP; break;
        case 1: f.cfFormat = (CLIPFORMAT)PreferredEffectFormat(); break;
        case 2: f.cfFormat = (CLIPFORMAT)PerformedEffectFormat(); break;
        case 3: f.cfFormat = (CLIPFORMAT)FileNameWFormat(); break;
        case 4: f.cfFormat = (CLIPFORMAT)FileNameFormat(); break;
        default: f.cfFormat = (CLIPFORMAT)ShellIdListFormat(); break;
        }
        return f;
    }
    LONG ref_ = 1;
    ULONG pos_ = 0;
    ULONG count_ = 0;
};

} // namespace

// ---------------------------------------------------------------------------
// FileDataObject
// ---------------------------------------------------------------------------
FileDataObject::FileDataObject(const std::vector<std::wstring>& paths)
    : paths_(paths), shell_id_list_(PrepareShellIdList(paths)) {}

FileDataObject::~FileDataObject() {
    for (const auto& format : stored_formats_) GlobalFree(format.data);
}

FileDataObject* FileDataObject::Create(const std::vector<std::wstring>& paths) {
    return new FileDataObject(paths);
}

HRESULT FileDataObject::QueryInterface(REFIID riid, void** out) {
    if (!out) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDataObject) {
        *out = static_cast<IDataObject*>(this);
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

ULONG FileDataObject::AddRef() {
    return ++ref_;
}

ULONG FileDataObject::Release() {
    LONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

HGLOBAL FileDataObject::RenderHDrop() const {
    size_t chars = 1;
    for (const auto& p : paths_) chars += p.size() + 1;
    size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!h) return nullptr;
    auto* df = static_cast<DROPFILES*>(GlobalLock(h));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES));
    for (const auto& p : paths_) {
        std::memcpy(dst, p.c_str(), p.size() * sizeof(wchar_t));
        dst += p.size() + 1;
    }
    GlobalUnlock(h);
    return h;
}

HGLOBAL FileDataObject::RenderDword(DWORD v) const {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (!h) return nullptr;
    *static_cast<DWORD*>(GlobalLock(h)) = v;
    GlobalUnlock(h);
    return h;
}

HGLOBAL FileDataObject::RenderFileNameW() const {
    if (paths_.empty()) return nullptr;
    const std::wstring& w = paths_[0];
    const SIZE_T bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!h) return nullptr;
    std::memcpy(GlobalLock(h), w.c_str(), bytes);
    GlobalUnlock(h);
    return h;
}

HGLOBAL FileDataObject::RenderFileNameA() const {
    if (paths_.empty()) return nullptr;
    const int n = WideCharToMultiByte(CP_ACP, 0, paths_[0].c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return nullptr;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, static_cast<SIZE_T>(n));
    if (!h) return nullptr;
    WideCharToMultiByte(CP_ACP, 0, paths_[0].c_str(), -1,
                        static_cast<char*>(GlobalLock(h)), n, nullptr, nullptr);
    GlobalUnlock(h);
    return h;
}

HGLOBAL FileDataObject::RenderShellIdList() const {
    const HGLOBAL prepared = shell_id_list_->data.load();
    return prepared ? OleDuplicateData(prepared, static_cast<CLIPFORMAT>(ShellIdListFormat()), 0) : nullptr;
}

namespace {

HGLOBAL BuildShellIdList(const std::vector<std::wstring>& paths) {
    if (paths.empty() || paths.size() > ipc::kMaxPayload / sizeof(UINT) - 2) return nullptr;
    std::vector<std::vector<uint8_t>> pidls;
    pidls.reserve(paths.size());
    const auto deadline = GetTickCount64() + 4000;
    for (const auto& path : paths) {
        const auto now = GetTickCount64();
        if (now >= deadline) return nullptr;
        ipc::ShellQueryRequest request;
        request.kind = ipc::ShellQueryKind::ParsePidl;
        request.path = path;
        ipc::ShellQueryResult result;
        if (!ipc::QueryShell(request, result, {}, static_cast<DWORD>(deadline - now)) ||
            FAILED(result.error) || !ipc::ValidShellPidl(result.pidl)) return nullptr;
        pidls.push_back(std::move(result.pidl));
    }
    auto last_offset = [](const std::vector<uint8_t>& pidl) {
        size_t offset = 0, last = 0;
        while (offset + sizeof(uint16_t) < pidl.size()) {
            uint16_t size = 0;
            std::memcpy(&size, pidl.data() + offset, sizeof(size));
            if (!size) break;
            last = offset;
            offset += size;
        }
        return last;
    };
    const size_t parent_prefix = last_offset(pidls.front());
    std::vector<uint8_t> parent(pidls.front().begin(), pidls.front().begin() + parent_prefix);
    parent.resize(parent_prefix + sizeof(uint16_t), 0);
    bool same_parent = true;
    for (size_t i = 1; same_parent && i < pidls.size(); ++i) {
        same_parent = last_offset(pidls[i]) == parent_prefix &&
            std::equal(parent.begin(), parent.begin() + parent_prefix, pidls[i].begin());
    }
    // ILIsEqual can bind a namespace provider. Binary-identical parents use
    // relative children; otherwise the desktop parent accepts absolute PIDLs.
    const UINT cidl = static_cast<UINT>(pidls.size());
    const UINT header = static_cast<UINT>(sizeof(UINT) * (cidl + 2));
    const size_t parent_size = same_parent ? parent.size() : sizeof(uint16_t);
    if (parent_size > ipc::kMaxPayload - header) return nullptr;
    size_t total = header + parent_size;
    for (const auto& pidl : pidls) {
        const size_t size = pidl.size() - (same_parent ? parent_prefix : 0);
        if (size > ipc::kMaxPayload - total) return nullptr;
        total += size;
    }
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, total);
    if (!h) return nullptr;
    auto* base = static_cast<BYTE*>(GlobalLock(h));
    if (!base) { GlobalFree(h); return nullptr; }
    auto* ida = reinterpret_cast<CIDA*>(base);
    ida->cidl = cidl;
    UINT offset = header;
    ida->aoffset[0] = offset;
    if (same_parent) {
        const UINT sz = static_cast<UINT>(parent.size());
        std::memcpy(base + offset, parent.data(), sz);
        offset += sz;
    } else {
        offset += 2;
    }
    for (UINT i = 0; i < cidl; ++i) {
        ida->aoffset[i + 1] = offset;
        const size_t prefix = same_parent ? parent_prefix : 0;
        const UINT sz = static_cast<UINT>(pidls[i].size() - prefix);
        std::memcpy(base + offset, pidls[i].data() + prefix, sz);
        offset += sz;
    }
    GlobalUnlock(h);
    return h;
}

} // namespace

bool FileDataObject::IsSupportedFormat(const FORMATETC* fmt) const {
    if (!fmt || fmt->dwAspect != DVASPECT_CONTENT) return false;
    if ((fmt->tymed & TYMED_HGLOBAL) == 0) return false;
    return fmt->cfFormat == CF_HDROP ||
           fmt->cfFormat == (CLIPFORMAT)PreferredEffectFormat() ||
           fmt->cfFormat == (CLIPFORMAT)PerformedEffectFormat() ||
           fmt->cfFormat == (CLIPFORMAT)FileNameWFormat() ||
           fmt->cfFormat == (CLIPFORMAT)FileNameFormat() ||
           (fmt->cfFormat == (CLIPFORMAT)ShellIdListFormat() && shell_id_list_->data.load()) ||
           std::any_of(stored_formats_.begin(), stored_formats_.end(), [&](const auto& stored) {
               return stored.format == fmt->cfFormat;
           });
}

HRESULT FileDataObject::QueryGetData(FORMATETC* fmt) {
    return IsSupportedFormat(fmt) ? S_OK : DV_E_FORMATETC;
}

HRESULT FileDataObject::GetData(FORMATETC* fmt, STGMEDIUM* out) {
    if (!out) return E_POINTER;
    std::memset(out, 0, sizeof(*out));
    if (!IsSupportedFormat(fmt)) return DV_E_FORMATETC;
    HGLOBAL h = nullptr;
    if (fmt->cfFormat == CF_HDROP) {
        h = RenderHDrop();
    } else if (fmt->cfFormat == (CLIPFORMAT)PreferredEffectFormat()) {
        h = RenderDword(preferred_effect_);
    } else if (fmt->cfFormat == (CLIPFORMAT)PerformedEffectFormat()) {
        h = RenderDword(performed_effect_);
    } else if (fmt->cfFormat == (CLIPFORMAT)FileNameWFormat()) {
        h = RenderFileNameW();
    } else if (fmt->cfFormat == (CLIPFORMAT)FileNameFormat()) {
        h = RenderFileNameA();
    } else if (fmt->cfFormat == (CLIPFORMAT)ShellIdListFormat()) {
        h = RenderShellIdList();
        if (!h) return E_FAIL;
    } else {
        for (const auto& stored : stored_formats_) {
            if (stored.format == fmt->cfFormat) {
                h = OleDuplicateData(stored.data, stored.format, 0);
                break;
            }
        }
    }
    if (!h) return E_OUTOFMEMORY;
    out->tymed = TYMED_HGLOBAL;
    out->hGlobal = h;
    return S_OK;
}

HRESULT FileDataObject::SetData(FORMATETC* fmt, STGMEDIUM* medium, BOOL release) {
    if (!fmt || !medium) return E_INVALIDARG;
    if (medium->tymed != TYMED_HGLOBAL || !medium->hGlobal) return DV_E_TYMED;
    if (fmt->cfFormat == (CLIPFORMAT)PerformedEffectFormat() ||
        fmt->cfFormat == (CLIPFORMAT)PreferredEffectFormat()) {
        if (GlobalSize(medium->hGlobal) < sizeof(DWORD)) return DV_E_FORMATETC;
        auto* p = static_cast<DWORD*>(GlobalLock(medium->hGlobal));
        if (!p) return E_FAIL;
        if (fmt->cfFormat == (CLIPFORMAT)PerformedEffectFormat()) performed_effect_ = *p;
        else preferred_effect_ = *p;
        GlobalUnlock(medium->hGlobal);
    } else {
        // Explorer and the drag-image helper write private feedback formats.
        HGLOBAL copy = OleDuplicateData(medium->hGlobal, fmt->cfFormat, 0);
        if (!copy) return E_OUTOFMEMORY;
        auto found = std::find_if(stored_formats_.begin(), stored_formats_.end(), [&](const auto& stored) {
            return stored.format == fmt->cfFormat;
        });
        if (found == stored_formats_.end()) stored_formats_.push_back({fmt->cfFormat, copy});
        else {
            GlobalFree(found->data);
            found->data = copy;
        }
    }
    if (release) ReleaseStgMedium(medium);
    return S_OK;
}

HRESULT FileDataObject::EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) {
    if (!out) return E_POINTER;
    if (dir != DATADIR_GET) return E_NOTIMPL;
    *out = new FormatEnumerator(shell_id_list_->data.load() != nullptr);
    return S_OK;
}

// ---------------------------------------------------------------------------
// ListDropSource
// ---------------------------------------------------------------------------
thread_local ListDropSource* ListDropSource::tracking_preview_ = nullptr;

ListDropSource::ListDropSource(HWND owner, HBITMAP preview, BYTE opacity) {
    BITMAP bitmap{};
    POINT cursor{};
    if (!owner || !preview || !GetObjectW(preview, sizeof(bitmap), &bitmap) ||
        !GetCursorPos(&cursor)) return;
    preview_size_ = {bitmap.bmWidth, bitmap.bmHeight};
    preview_gap_ = MulDiv(12, GetDpiForWindow(owner), 96);
    preview_cursor_ = cursor;
    preview_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE |
        WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"STATIC", nullptr, WS_POPUP,
        0, 0, 0, 0, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!preview_) return;

    HDC memory = CreateCompatibleDC(nullptr);
    const auto previous = memory ? SelectObject(memory, preview) : nullptr;
    POINT origin{};
    POINT position = PreviewPosition(cursor);
    BLENDFUNCTION blend{AC_SRC_OVER, 0, opacity, AC_SRC_ALPHA};
    const BOOL presented = previous && previous != HGDI_ERROR && UpdateLayeredWindow(preview_, nullptr, &position,
        &preview_size_, memory, &origin, 0, &blend, ULW_ALPHA);
    if (previous && previous != HGDI_ERROR) SelectObject(memory, previous);
    if (memory) DeleteDC(memory);
    if (!presented) {
        ClosePreview();
        return;
    }
    ShowWindow(preview_, SW_SHOWNOACTIVATE);
    // OLE may stop issuing feedback when the pointer is outside a drop target.
    if (!tracking_preview_) {
        preview_hook_ = SetWindowsHookExW(WH_MOUSE, TrackPreviewMouse, nullptr, GetCurrentThreadId());
        if (preview_hook_) tracking_preview_ = this;
    }
}

ListDropSource::~ListDropSource() {
    ClosePreview();
}

void ListDropSource::ClosePreview() {
    if (preview_hook_) {
        UnhookWindowsHookEx(preview_hook_);
        preview_hook_ = nullptr;
        tracking_preview_ = nullptr;
    }
    if (preview_) {
        DestroyWindow(preview_);
        preview_ = nullptr;
    }
}

LRESULT CALLBACK ListDropSource::TrackPreviewMouse(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && tracking_preview_ && (message == WM_MOUSEMOVE || message == WM_NCMOUSEMOVE))
        tracking_preview_->MovePreview(reinterpret_cast<const MOUSEHOOKSTRUCT*>(data)->pt);
    return CallNextHookEx(nullptr, code, message, data);
}

void ListDropSource::MovePreview(POINT cursor) {
    if (cursor.x == preview_cursor_.x && cursor.y == preview_cursor_.y) return;
    preview_cursor_ = cursor;
    const auto position = PreviewPosition(cursor);
    SetWindowPos(preview_, nullptr, position.x, position.y, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

POINT ListDropSource::PreviewPosition(POINT cursor) const {
    POINT position{cursor.x + preview_gap_, cursor.y - preview_gap_ - preview_size_.cy};
    MONITORINFO info{sizeof(info)};
    if (GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &info)) {
        const auto& bounds = info.rcMonitor;
        if (position.y < bounds.top || position.x + preview_size_.cx > bounds.right)
            position.x = cursor.x - preview_gap_ - preview_size_.cx;
        position.x = std::max(bounds.left, position.x);
        position.y = std::max(bounds.top, position.y);
    }
    return position;
}

HRESULT ListDropSource::QueryInterface(REFIID riid, void** out) {
    if (!out) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropSource) {
        *out = static_cast<IDropSource*>(this);
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

ULONG ListDropSource::Release() {
    LONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

HRESULT ListDropSource::QueryContinueDrag(BOOL escape_pressed, DWORD key_state) {
    if (escape_pressed && esc_hook_ && esc_hook_()) return S_OK; // spring-back
    if (!escape_pressed && (key_state & (MK_LBUTTON | MK_RBUTTON))) return S_OK;
    ClosePreview();
    return escape_pressed ? DRAGDROP_S_CANCEL : DRAGDROP_S_DROP;
}

HRESULT ListDropSource::GiveFeedback(DWORD) {
    POINT cursor{};
    if (preview_ && !preview_hook_ && GetCursorPos(&cursor)) MovePreview(cursor);
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

namespace {

DWORD RunFileDragDrop(const std::vector<std::wstring>& paths, DWORD allowed_effects,
                      std::function<bool()> esc_consumed,
                      HRESULT (WINAPI *loop)(IDataObject*, IDropSource*, DWORD, DWORD*),
                      HWND owner = nullptr, HBITMAP preview = nullptr, BYTE opacity = 255) {
    if (paths.empty()) return DROPEFFECT_NONE;

    auto* data = FileDataObject::Create(paths);
    FORMATETC fmt{ (CLIPFORMAT)PreferredEffectFormat(), nullptr, DVASPECT_CONTENT, -1,
                   TYMED_HGLOBAL };
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (medium.hGlobal) {
        if (auto* value = static_cast<DWORD*>(GlobalLock(medium.hGlobal))) {
            *value = allowed_effects;
            GlobalUnlock(medium.hGlobal);
            if (FAILED(data->SetData(&fmt, &medium, TRUE))) ReleaseStgMedium(&medium);
        } else ReleaseStgMedium(&medium);
    }

    auto* source = new ListDropSource(owner, preview, opacity);
    source->SetEscHook(std::move(esc_consumed));
    DWORD effect = DROPEFFECT_NONE;
    const HRESULT result = loop(data, source, allowed_effects, &effect);
    if (result != DRAGDROP_S_DROP) effect = DROPEFFECT_NONE;
    else if (effect == DROPEFFECT_NONE) effect = data->PerformedEffect() & allowed_effects;
    source->Release();
    data->Release();
    return effect;
}

} // namespace

DWORD DoFileDragDrop(const std::vector<std::wstring>& paths, DWORD allowed_effects,
                     std::function<bool()> esc_consumed, HWND owner, HBITMAP preview, BYTE opacity) {
    return RunFileDragDrop(paths, allowed_effects, std::move(esc_consumed), ::DoDragDrop,
                           owner, preview, opacity);
}

#ifdef PULSE_DRAG_DROP_TESTING
namespace testing {

void SetShellIdListRenderer(ShellIdListRenderer renderer) {
    shell_renderer = renderer ? renderer : BuildShellIdList;
}

bool WaitForShellIdListWorker(DWORD timeout_ms) {
    const ULONGLONG start = GetTickCount64();
    while (shell_worker_busy.load()) {
        if (GetTickCount64() - start >= timeout_ms) return false;
        Sleep(1);
    }
    return true;
}

DWORD RunFileDragDrop(const std::vector<std::wstring>& paths, DWORD allowed, DragLoop loop) {
    return pulse::ui::RunFileDragDrop(paths, allowed, {}, loop);
}

} // namespace testing
#endif

// ---------------------------------------------------------------------------
// WindowDropTarget
// ---------------------------------------------------------------------------
struct DropVolumeProbe {
    std::wstring device;
    std::atomic_bool confirmed = false;
};

void WindowDropTarget::ResetVolumeProbes() {
    source_volume_.reset();
    dest_volume_.reset();
    volume_destination_.clear();
    same_volume_shown_ = false;
}

bool WindowDropTarget::SameDropVolume(const std::vector<std::wstring>& sources,
                                      const std::wstring& destination, const QueueProbe& queue) {
    // Drop extracts a fresh HDROP and stops the hover session. Never promote
    // a displayed copy to a move on the strength of a late completion.
    if (!HasActiveDrag())
        return same_volume_shown_ && destination == volume_destination_ && sources == sources_;
    if (&sources != &sources_ && sources != sources_) return false;
    const auto probe = [&](const std::vector<std::wstring>& paths) {
        auto result = std::make_shared<DropVolumeProbe>();
        queue([weak = std::weak_ptr(result), paths] {
            auto volume = LocalDropVolume(paths, [&] { return weak.expired(); });
            auto live = weak.lock();
            if (!live || volume.empty()) return false;
            live->device = std::move(volume);
            live->confirmed.store(true);
            return true;
        });
        return result;
    };
    if (!source_volume_) source_volume_ = probe(sources);
    if (!dest_volume_ || volume_destination_ != destination) {
        volume_destination_ = destination;
        dest_volume_ = probe({destination});
    }
    same_volume_shown_ = source_volume_->confirmed.load() && dest_volume_->confirmed.load() &&
        source_volume_->device == dest_volume_->device;
    return same_volume_shown_;
}

WindowDropTarget::WindowDropTarget(HWND hwnd, DropTargetCallbacks cb)
    : hwnd_(hwnd), cb_(std::move(cb)) {}

HRESULT WindowDropTarget::QueryInterface(REFIID riid, void** out) {
    if (!out) return E_POINTER;
    if (riid == IID_IUnknown || riid == IID_IDropTarget) {
        *out = static_cast<IDropTarget*>(this);
        AddRef();
        return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
}

ULONG WindowDropTarget::Release() {
    LONG r = --ref_;
    if (r == 0) delete this;
    return r;
}

POINT WindowDropTarget::ClientPoint(POINTL pt) const {
    POINT p{ pt.x, pt.y };
    ScreenToClient(hwnd_, &p);
    return p;
}

HRESULT WindowDropTarget::DragEnter(IDataObject* obj, DWORD key_state, POINTL pt,
                                    DWORD* effect) {
    if (!effect) return E_POINTER;
    ResetVolumeProbes();
    sources_.clear();
    virtual_files_ = false;
    preferred_ = 0;
    drag_allowed_ = DROPEFFECT_NONE;
    if (virtual_drop_active_) { *effect = DROPEFFECT_NONE; return S_OK; }
    if (!ExtractHDropPaths(obj, sources_)) virtual_files_ = ops::HasShellFileData(obj);
    if (sources_.empty() && !virtual_files_) {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    if (!virtual_files_) preferred_ = PreferredDropEffect(obj);
    drag_point_ = ClientPoint(pt);
    drag_keys_ = key_state | ((GetKeyState(VK_MENU) & 0x8000) ? 0x20u : 0u);
    drag_allowed_ = *effect & (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    *effect = RefreshDragFeedback();
    return S_OK;
}

HRESULT WindowDropTarget::DragOver(DWORD key_state, POINTL pt, DWORD* effect) {
    if (!effect) return E_POINTER;
    if (sources_.empty() && !virtual_files_) {
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
    drag_point_ = ClientPoint(pt);
    drag_keys_ = (drag_keys_ & MK_RBUTTON) | (key_state & ~MK_RBUTTON);
    drag_allowed_ = *effect & (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    *effect = RefreshDragFeedback();
    return S_OK;
}

DWORD WindowDropTarget::RefreshDragFeedback() {
    if (HasActiveDrag()) same_volume_shown_ = false;
    drag_keys_ = (drag_keys_ & ~0x20u) | ((GetKeyState(VK_MENU) & 0x8000) ? 0x20u : 0u);
    if (virtual_files_) {
        const DWORD allowed = VirtualCopyAllowed(drag_keys_, drag_allowed_) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
        return cb_.virtual_destination &&
            !cb_.virtual_destination(drag_point_, drag_keys_, allowed, DROPEFFECT_COPY).empty()
            ? allowed : DROPEFFECT_NONE;
    }
    return !sources_.empty() && drag_allowed_ && cb_.drag_over
        ? cb_.drag_over(sources_, drag_point_, drag_keys_, drag_allowed_, preferred_) & drag_allowed_
        : DROPEFFECT_NONE;
}

HRESULT WindowDropTarget::DragLeave() {
    ResetVolumeProbes();
    sources_.clear();
    virtual_files_ = false;
    preferred_ = 0;
    drag_allowed_ = DROPEFFECT_NONE;
    if (cb_.drag_leave) cb_.drag_leave();
    return S_OK;
}

HRESULT WindowDropTarget::Drop(IDataObject* obj, DWORD key_state, POINTL pt, DWORD* effect) {
    if (!effect) return E_POINTER;
    if (virtual_drop_active_) { *effect = DROPEFFECT_NONE; return S_OK; }
    // Drop normally arrives after button release. Keep the initiating button
    // through the last DragOver, but never carry it over to another drag.
    if (drag_allowed_) key_state = (key_state & ~MK_RBUTTON) | (drag_keys_ & MK_RBUTTON);
    // Stop hover actions before asking the data object for formats, which can pump messages.
    drag_allowed_ = DROPEFFECT_NONE;
    const DWORD allowed = *effect & (DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK);
    std::vector<std::wstring> sources;
    const bool paths = allowed && ExtractHDropPaths(obj, sources);
    key_state |= (GetKeyState(VK_MENU) & 0x8000) ? 0x20u : 0u;
    if (!paths && VirtualCopyAllowed(key_state, allowed) &&
        cb_.virtual_destination && ops::HasShellFileData(obj)) {
        const auto destination = cb_.virtual_destination(ClientPoint(pt), key_state,
            DROPEFFECT_COPY, DROPEFFECT_COPY);
        if (!destination.empty()) {
            AddRef();
            virtual_drop_active_ = true;
            DragLeave();
            const HRESULT result = CopyVirtualDrop(hwnd_, obj, destination);
            virtual_drop_active_ = false;
            *effect = SUCCEEDED(result) ? DROPEFFECT_COPY : DROPEFFECT_NONE;
            if (cb_.virtual_complete && (!hwnd_ || IsWindow(hwnd_))) cb_.virtual_complete(result);
            Release();
            return S_OK;
        }
    }
    if (!paths) {
        *effect = DROPEFFECT_NONE;
        DragLeave();
        return S_OK;
    }
    // The dropped object may differ from the object passed to DragEnter.
    const DWORD preferred = PreferredDropEffect(obj);
    DWORD performed = cb_.drop ? cb_.drop(sources, ClientPoint(pt), key_state, allowed, preferred) & allowed
                               : DROPEFFECT_NONE;
    ResetVolumeProbes();
    *effect = performed;
    // Tell the source what we did (Explorer uses this for move semantics).
    FORMATETC fmt{ (CLIPFORMAT)PerformedEffectFormat(), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM medium{};
    medium.tymed = TYMED_HGLOBAL;
    medium.hGlobal = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
    if (medium.hGlobal) {
        if (DWORD* value = static_cast<DWORD*>(GlobalLock(medium.hGlobal))) {
            *value = performed;
            GlobalUnlock(medium.hGlobal);
            if (FAILED(obj->SetData(&fmt, &medium, TRUE))) ReleaseStgMedium(&medium);
        } else ReleaseStgMedium(&medium);
    }
    sources_.clear();
    preferred_ = 0;
    return S_OK;
}

} // namespace pulse::ui
