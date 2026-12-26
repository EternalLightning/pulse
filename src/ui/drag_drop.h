// SPDX-License-Identifier: Apache-2.0
// Pulse project; see LICENSE and NOTICE for licensing and attribution.
// Modified by EternalLightning for this independent distribution, including licensing notices.
// Existing third-party notices and license terms remain applicable.

// drag_drop.h — OLE drag & drop for the file list.
//
// Drag-out: FileDataObject (CF_HDROP + FileNameW + asynchronously prepared
// CFSTR_SHELLIDLIST), plus ListDropSource, so drags land in
// Explorer, AutoCAD, and other OLE targets.
// Drop-in: WindowDropTarget registered on the main window; all hit
// decisions (folder row / breadcrumb segment / sidebar item / tray) are
// delegated to the app through DropTargetCallbacks.
//
// The effect helpers are pure functions so the console self-test can cover
// the Explorer-compatible modifier semantics (same volume => move,
// cross volume => copy, Ctrl => copy, Shift => move) without a GUI.
#pragma once
#include <windows.h>
#include <objidl.h>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace pulse::ui {

struct ShellIdListState;
struct DropVolumeProbe;

// ---------------------------------------------------------------------------
// Pure helpers (unit-testable, no OLE).
// ---------------------------------------------------------------------------

// "C:\" for drive paths, "\\server\share" for UNC, "" when undetermined.
std::wstring VolumeRoot(const std::wstring& path);

// Modifiers win; an unambiguous source preference overrides the volume default.
// COPY|MOVE means either is fine, as published by Pulse's own drags.
DWORD ComputeDropEffect(DWORD key_state, bool confirmed_same_volume, DWORD allowed,
                        DWORD preferred_effect = 0);

// Compare the drive mapping with the NT path returned by an open handle.
bool OnLocalDropDevice(std::wstring_view device, std::wstring_view resolved_path);

// Blocking. Returns an empty identity if any item is unknown or on another volume.
std::wstring LocalDropVolume(const std::vector<std::wstring>& paths,
                             const std::function<bool()>& cancelled = {});

// First source that is a real directory (not a file or broken path).
// Used when dropping onto a pane header to navigate instead of copy/move.
std::wstring FirstDroppableFolder(const std::vector<std::wstring>& sources,
                                  const std::function<bool()>& cancelled = {});

// True when path looks like a .lnk, so a header drop can try to open the target.
bool LooksLikeFolderShortcut(const std::wstring& path);

// ---------------------------------------------------------------------------
// IDataObject inspection (drop-in side).
// ---------------------------------------------------------------------------
bool ExtractHDropPaths(IDataObject* obj, std::vector<std::wstring>& out);
DWORD PreferredDropEffect(IDataObject* obj); // 0 when absent

// ---------------------------------------------------------------------------
// Drag-out objects.
// ---------------------------------------------------------------------------
class FileDataObject final : public IDataObject {
public:
    // ref-counted; initial ref = 1. paths must be plain (no \\?\ prefix).
    static FileDataObject* Create(const std::vector<std::wstring>& paths);

    DWORD PerformedEffect() const { return performed_effect_; }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override;
    IFACEMETHODIMP_(ULONG) AddRef() override;
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP GetData(FORMATETC* fmt, STGMEDIUM* out) override;
    IFACEMETHODIMP GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    IFACEMETHODIMP QueryGetData(FORMATETC* fmt) override;
    IFACEMETHODIMP GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    IFACEMETHODIMP SetData(FORMATETC* fmt, STGMEDIUM* medium, BOOL release) override;
    IFACEMETHODIMP EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override;
    IFACEMETHODIMP DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    IFACEMETHODIMP DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    IFACEMETHODIMP EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    explicit FileDataObject(const std::vector<std::wstring>& paths);
    ~FileDataObject();

    HGLOBAL RenderHDrop() const;
    HGLOBAL RenderDword(DWORD v) const;
    HGLOBAL RenderFileNameW() const;
    HGLOBAL RenderFileNameA() const;
    HGLOBAL RenderShellIdList() const;
    bool IsSupportedFormat(const FORMATETC* fmt) const;

    LONG ref_ = 1;
    std::vector<std::wstring> paths_;
    std::shared_ptr<ShellIdListState> shell_id_list_;
    DWORD preferred_effect_ = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    DWORD performed_effect_ = 0;
    struct StoredFormat { CLIPFORMAT format; HGLOBAL data; };
    std::vector<StoredFormat> stored_formats_;
};

class ListDropSource final : public IDropSource {
public:
    ListDropSource(HWND owner = nullptr, HBITMAP preview = nullptr, BYTE opacity = 255);
    // When set and returning true, Esc is consumed by the drop target
    // (spring-loaded "go back") instead of cancelling the drag.
    void SetEscHook(std::function<bool()> hook) { esc_hook_ = std::move(hook); }

    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override;
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP QueryContinueDrag(BOOL escape_pressed, DWORD key_state) override;
    IFACEMETHODIMP GiveFeedback(DWORD) override;

private:
    ~ListDropSource();
    void ClosePreview();
    void MovePreview(POINT cursor);
    POINT PreviewPosition(POINT cursor) const;
    static LRESULT CALLBACK TrackPreviewMouse(int code, WPARAM message, LPARAM data);
    static thread_local ListDropSource* tracking_preview_;

    LONG ref_ = 1;
    std::function<bool()> esc_hook_;
    HWND preview_ = nullptr;
    SIZE preview_size_{};
    POINT preview_cursor_{};
    LONG preview_gap_ = 0;
    HHOOK preview_hook_ = nullptr;
};

// Runs the modal DoDragDrop loop. Returns the performed DROPEFFECT_*.
DWORD DoFileDragDrop(const std::vector<std::wstring>& paths, DWORD allowed_effects,
                     std::function<bool()> esc_consumed, HWND owner, HBITMAP preview, BYTE opacity);

#ifdef PULSE_DRAG_DROP_TESTING
namespace testing {
using ShellIdListRenderer = HGLOBAL (*)(const std::vector<std::wstring>&);
void SetShellIdListRenderer(ShellIdListRenderer renderer);
bool WaitForShellIdListWorker(DWORD timeout_ms);
using DragLoop = HRESULT (WINAPI *)(IDataObject*, IDropSource*, DWORD, DWORD*);
DWORD RunFileDragDrop(const std::vector<std::wstring>& paths, DWORD allowed,
                      DragLoop loop);
}
#endif

// ---------------------------------------------------------------------------
// Drop-in target.
// ---------------------------------------------------------------------------
struct DropTargetCallbacks {
    // pt in client coordinates; sources already extracted from CF_HDROP.
    // Return the DROPEFFECT_* to show (badge + cursor follow it).
    std::function<DWORD(const std::vector<std::wstring>& sources, POINT pt,
                        DWORD key_state, DWORD allowed, DWORD preferred)> drag_over;
    std::function<void()> drag_leave;
    // Returns the performed effect.
    std::function<DWORD(const std::vector<std::wstring>& sources, POINT pt,
                        DWORD key_state, DWORD allowed, DWORD preferred)> drop;
    // Virtual files have no source paths. Resolve a writable filesystem folder;
    // the target copies on an STA worker and reports completion on this thread.
    std::function<std::wstring(POINT, DWORD, DWORD, DWORD)> virtual_destination;
    std::function<void(HRESULT)> virtual_complete;
};

class WindowDropTarget final : public IDropTarget {
public:
    WindowDropTarget(HWND hwnd, DropTargetCallbacks cb);
    bool HasActiveDrag() const { return drag_allowed_ != DROPEFFECT_NONE; }
    DWORD RefreshDragFeedback();
    using QueueProbe = std::function<void(std::function<bool()>)>;
    bool SameDropVolume(const std::vector<std::wstring>& sources, const std::wstring& destination,
                        const QueueProbe& queue);

    IFACEMETHODIMP QueryInterface(REFIID riid, void** out) override;
    IFACEMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    IFACEMETHODIMP_(ULONG) Release() override;
    IFACEMETHODIMP DragEnter(IDataObject* obj, DWORD key_state, POINTL pt, DWORD* effect) override;
    IFACEMETHODIMP DragOver(DWORD key_state, POINTL pt, DWORD* effect) override;
    IFACEMETHODIMP DragLeave() override;
    IFACEMETHODIMP Drop(IDataObject* obj, DWORD key_state, POINTL pt, DWORD* effect) override;

private:
    POINT ClientPoint(POINTL pt) const;
    void ResetVolumeProbes();

    LONG ref_ = 1;
    HWND hwnd_ = nullptr;
    DropTargetCallbacks cb_;
    std::vector<std::wstring> sources_; // cached from DragEnter
    std::shared_ptr<DropVolumeProbe> source_volume_, dest_volume_;
    std::wstring volume_destination_;
    bool same_volume_shown_ = false;
    DWORD preferred_ = 0;
    POINT drag_point_{};
    DWORD drag_keys_ = 0;
    DWORD drag_allowed_ = DROPEFFECT_NONE;
    bool virtual_files_ = false;
    bool virtual_drop_active_ = false;
};

} // namespace pulse::ui
