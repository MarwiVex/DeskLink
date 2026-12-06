#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include "transfer/edge_drag_drop.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace desklink {

namespace fs = std::filesystem;

namespace {
constexpr UINT WM_UPDATE_EDGE_STRIPS = WM_APP + 201;
constexpr UINT WM_LAUNCH_OLE_DROP = WM_APP + 202;

// Minimal OLE IDataObject supporting CF_HDROP + CFSTR_FILEDESCRIPTORW + CFSTR_FILECONTENTS (IStream)
class VirtualFileDataObject final : public IDataObject {
public:
    explicit VirtualFileDataObject(std::vector<std::string> paths) : paths_(std::move(paths)) {
        cf_fdesc_ = RegisterClipboardFormatW(CFSTR_FILEDESCRIPTORW);
        cf_fcont_ = RegisterClipboardFormatW(CFSTR_FILECONTENTS);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* fmt, STGMEDIUM* med) override {
        if (!fmt || !med) return E_INVALIDARG;
        std::memset(med, 0, sizeof(*med));

        if (fmt->cfFormat == CF_HDROP && (fmt->tymed & TYMED_HGLOBAL)) {
            std::wstring multi;
            for (const auto& p : paths_) {
                multi += utf8_to_wide(p);
                multi.push_back(L'\0');
            }
            multi.push_back(L'\0');
            const size_t sz = sizeof(DROPFILES) + multi.size() * sizeof(wchar_t);
            HGLOBAL hg = GlobalAlloc(GHND, sz);
            if (!hg) return E_OUTOFMEMORY;
            auto* df = static_cast<DROPFILES*>(GlobalLock(hg));
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), multi.data(), multi.size() * sizeof(wchar_t));
            GlobalUnlock(hg);
            med->tymed = TYMED_HGLOBAL;
            med->hGlobal = hg;
            return S_OK;
        }

        if (fmt->cfFormat == cf_fdesc_ && (fmt->tymed & TYMED_HGLOBAL)) {
            const size_t cnt = paths_.size();
            const size_t sz = sizeof(UINT) + cnt * sizeof(FILEDESCRIPTORW);
            HGLOBAL hg = GlobalAlloc(GHND, sz);
            if (!hg) return E_OUTOFMEMORY;
            auto* fgd = static_cast<FILEGROUPDESCRIPTORW*>(GlobalLock(hg));
            fgd->cItems = static_cast<UINT>(cnt);
            for (size_t i = 0; i < cnt; ++i) {
                std::error_code ec;
                const uint64_t fsz = fs::file_size(paths_[i], ec);
                fgd->fgd[i].dwFlags = FD_FILESIZE | FD_ATTRIBUTES;
                fgd->fgd[i].dwFileAttributes = FILE_ATTRIBUTE_NORMAL;
                fgd->fgd[i].nFileSizeLow = static_cast<DWORD>(fsz & 0xFFFFFFFFULL);
                fgd->fgd[i].nFileSizeHigh = static_cast<DWORD>(fsz >> 32);
                const std::wstring name = utf8_to_wide(fs::path(paths_[i]).filename().string());
                wcsncpy_s(fgd->fgd[i].cFileName, name.c_str(), MAX_PATH - 1);
            }
            GlobalUnlock(hg);
            med->tymed = TYMED_HGLOBAL;
            med->hGlobal = hg;
            return S_OK;
        }

        if (fmt->cfFormat == cf_fcont_ && (fmt->tymed & TYMED_ISTREAM)) {
            const LONG idx = fmt->lindex < 0 ? 0 : fmt->lindex;
            if (static_cast<size_t>(idx) >= paths_.size()) return DV_E_LINDEX;
            IStream* stream = nullptr;
            if (FAILED(SHCreateStreamOnFileEx(utf8_to_wide(paths_[idx]).c_str(),
                                              STGM_READ | STGM_SHARE_DENY_WRITE,
                                              FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream))) {
                return E_FAIL;
            }
            med->tymed = TYMED_ISTREAM;
            med->pstm = stream;
            return S_OK;
        }

        return DV_E_FORMATETC;
    }

    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* fmt) override {
        if (!fmt) return E_INVALIDARG;
        if (fmt->cfFormat == CF_HDROP && (fmt->tymed & TYMED_HGLOBAL)) return S_OK;
        if (fmt->cfFormat == cf_fdesc_ && (fmt->tymed & TYMED_HGLOBAL)) return S_OK;
        if (fmt->cfFormat == cf_fcont_ && (fmt->tymed & TYMED_ISTREAM)) return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override {
        if (dir == DATADIR_GET) {
            FORMATETC fmts[2]{};
            fmts[0].cfFormat = CF_HDROP;
            fmts[0].dwAspect = DVASPECT_CONTENT;
            fmts[0].lindex = -1;
            fmts[0].tymed = TYMED_HGLOBAL;
            fmts[1].cfFormat = static_cast<CLIPFORMAT>(cf_fdesc_);
            fmts[1].dwAspect = DVASPECT_CONTENT;
            fmts[1].lindex = -1;
            fmts[1].tymed = TYMED_HGLOBAL;
            return SHCreateStdEnumFmtEtc(2, fmts, out);
        }
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    ~VirtualFileDataObject() = default;
    volatile LONG ref_ = 1;
    std::vector<std::string> paths_;
    UINT cf_fdesc_ = 0;
    UINT cf_fcont_ = 0;
};

class SimpleDropSource final : public IDropSource {
public:
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL esc, DWORD key_state) override {
        if (esc) return DRAGDROP_S_CANCEL;
        if ((key_state & MK_LBUTTON) == 0) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    ~SimpleDropSource() = default;
    volatile LONG ref_ = 1;
};

class EdgeStripDropTarget final : public IDropTarget {
public:
    EdgeStripDropTarget(SharedEdgeSegment seg, EdgeDropTriggeredCallback cb)
        : seg_(std::move(seg)), cb_(std::move(cb)) {}

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG r = InterlockedDecrement(&ref_);
        if (r == 0) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data_obj, DWORD, POINTL pt, DWORD* effect) override {
        if (effect) *effect = DROPEFFECT_COPY;
        std::vector<std::string> paths = extract_hdrop(data_obj);
        if (!paths.empty() && cb_) {
            cb_(seg_.to_peer, pt.x, pt.y, paths);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        if (effect) *effect = DROPEFFECT_COPY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data_obj, DWORD, POINTL pt, DWORD* effect) override {
        if (effect) *effect = DROPEFFECT_COPY;
        std::vector<std::string> paths = extract_hdrop(data_obj);
        if (!paths.empty() && cb_) {
            cb_(seg_.to_peer, pt.x, pt.y, paths);
        }
        return S_OK;
    }

private:
    ~EdgeStripDropTarget() = default;

    static std::vector<std::string> extract_hdrop(IDataObject* obj) {
        std::vector<std::string> paths;
        if (!obj) return paths;
        FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{};
        if (SUCCEEDED(obj->GetData(&fmt, &med)) && med.hGlobal) {
            HDROP drop = static_cast<HDROP>(GlobalLock(med.hGlobal));
            if (drop) {
                const UINT cnt = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < cnt; ++i) {
                    const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                    std::wstring ws(len + 1, L'\0');
                    DragQueryFileW(drop, i, ws.data(), len + 1);
                    ws.resize(len);
                    paths.push_back(wide_to_utf8(ws));
                }
                GlobalUnlock(med.hGlobal);
            }
            ReleaseStgMedium(&med);
        }
        return paths;
    }

    volatile LONG ref_ = 1;
    SharedEdgeSegment seg_;
    EdgeDropTriggeredCallback cb_;
};
} // namespace

EdgeDragDropManager::~EdgeDragDropManager() {
    stop();
}

bool EdgeDragDropManager::start(EdgeDropTriggeredCallback on_edge_drop) {
    stop();
    on_edge_drop_ = std::move(on_edge_drop);
    running_ = true;
    worker_ = std::thread(&EdgeDragDropManager::thread_proc, this);
    return true;
}

void EdgeDragDropManager::stop() {
    running_ = false;
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    thread_id_ = 0;
}

void EdgeDragDropManager::update_edge_strips(const PeerId& local_peer_id, const std::vector<SharedEdgeSegment>& edges) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_edges_.clear();
        for (const auto& e : edges) {
            if (e.from_peer == local_peer_id) {
                pending_edges_.push_back(e);
            }
        }
    }
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_UPDATE_EDGE_STRIPS, 0, 0);
    }
}

void EdgeDragDropManager::trigger_received_drop(const std::vector<std::string>& saved_paths) {
    if (saved_paths.empty() || thread_id_ == 0) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_drop_paths_ = saved_paths;
    }
    PostThreadMessageW(thread_id_, WM_LAUNCH_OLE_DROP, 0, 0);
}

void EdgeDragDropManager::rebuild_windows_on_thread() {
    for (void* h : strip_hwnds_) {
        HWND hwnd = static_cast<HWND>(h);
        RevokeDragDrop(hwnd);
        DestroyWindow(hwnd);
    }
    strip_hwnds_.clear();

    std::vector<SharedEdgeSegment> edges;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        edges = pending_edges_;
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    for (const auto& seg : edges) {
        const int x = std::min(seg.os_x1, seg.os_x2);
        const int y = std::min(seg.os_y1, seg.os_y2);
        const int w = std::max(2, std::abs(seg.os_x2 - seg.os_x1));
        const int h = std::max(2, std::abs(seg.os_y2 - seg.os_y1));

        HWND hwnd = CreateWindowExW(
            WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"DeskLinkEdgeDropStrip", L"", WS_POPUP,
            x, y, w, h, nullptr, nullptr, hinst, nullptr);
        if (hwnd) {
            SetLayeredWindowAttributes(hwnd, 0, 1, LWA_ALPHA);
            auto* dt = new EdgeStripDropTarget(seg, on_edge_drop_);
            RegisterDragDrop(hwnd, dt);
            dt->Release();
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
            strip_hwnds_.push_back(hwnd);
        }
    }
}

void EdgeDragDropManager::thread_proc() {
    OleInitialize(nullptr);
    thread_id_ = GetCurrentThreadId();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkEdgeDropStrip";
    RegisterClassExW(&wc);

    MSG msg{};
    while (running_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == WM_UPDATE_EDGE_STRIPS) {
            rebuild_windows_on_thread();
        } else if (msg.message == WM_LAUNCH_OLE_DROP) {
            std::vector<std::string> paths;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                paths = std::move(pending_drop_paths_);
                pending_drop_paths_.clear();
            }
            if (!paths.empty() && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
                auto* obj = new VirtualFileDataObject(paths);
                auto* src = new SimpleDropSource();
                DWORD eff = 0;
                DoDragDrop(obj, src, DROPEFFECT_COPY, &eff);
                src->Release();
                obj->Release();
            }
        } else {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    for (void* h : strip_hwnds_) {
        HWND hwnd = static_cast<HWND>(h);
        RevokeDragDrop(hwnd);
        DestroyWindow(hwnd);
    }
    strip_hwnds_.clear();
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    OleUninitialize();
}

} // namespace desklink
