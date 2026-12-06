#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include "transfer/clipboard_sync.h"
#include "transfer/wic_png.h"
#include "common/logger.h"
#include "common/win_utils.h"
#include "crypto/crypto_engine.h"

#include <cstring>

namespace desklink {

ClipboardSync* ClipboardSync::instance_ = nullptr;

namespace {
uint64_t hash_prefix_64(const uint8_t* data, size_t len) {
    const auto d = CryptoEngine::sha256(data, len);
    uint64_t v = 0;
    std::memcpy(&v, d.data(), sizeof(v));
    return v;
}

bool open_clipboard_retry(HWND hwnd) {
    for (int i = 0; i < 5; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(10);
    }
    return false;
}
} // namespace

ClipboardSync::~ClipboardSync() {
    stop();
}

bool ClipboardSync::start(const TransferSettings& settings, ClipboardCallbacks callbacks) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = settings;
        callbacks_ = std::move(callbacks);
    }
    instance_ = this;
    running_ = true;
    worker_ = std::thread(&ClipboardSync::thread_proc, this);
    return true;
}

void ClipboardSync::stop() {
    running_ = false;
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    hwnd_ = nullptr;
    thread_id_ = 0;
    if (instance_ == this) instance_ = nullptr;
}

void ClipboardSync::update_settings(const TransferSettings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = settings;
}

LRESULT CALLBACK ClipboardSync::wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    if (msg == WM_CLIPBOARDUPDATE && instance_) {
        instance_->handle_clipboard_update();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
}

void ClipboardSync::thread_proc() {
    thread_id_ = GetCurrentThreadId();
    cf_html_ = RegisterClipboardFormatW(L"HTML Format");
    cf_rtf_ = RegisterClipboardFormatW(L"Rich Text Format");
    cf_png_ = RegisterClipboardFormatW(L"PNG");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = reinterpret_cast<WNDPROC>(wnd_proc);
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkClipboardListener";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                                HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    hwnd_ = hwnd;
    if (hwnd) {
        AddClipboardFormatListener(hwnd);
    }

    MSG msg{};
    while (running_ && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hwnd) {
        RemoveClipboardFormatListener(hwnd);
        DestroyWindow(hwnd);
    }
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

void ClipboardSync::handle_clipboard_update() {
    if (suppress_next_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    TransferSettings s;
    ClipboardCallbacks cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s = settings_;
        cb = callbacks_;
    }
    if (!s.sync_clipboard) return;

    if (!open_clipboard_retry(static_cast<HWND>(hwnd_))) return;

    const size_t max_bytes = static_cast<size_t>(s.max_auto_clipboard_mb) * 1024ULL * 1024ULL;
    ClipboardPayloadMsg payload;
    bool captured = false;

    // 1. Check CF_HDROP (file copy/paste)
    if (s.sync_files_copy_paste && IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE h = GetClipboardData(CF_HDROP);
        if (h) {
            HDROP drop = static_cast<HDROP>(GlobalLock(h));
            if (drop) {
                const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
                std::vector<std::string> paths;
                for (UINT i = 0; i < count; ++i) {
                    const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                    std::wstring wp(len + 1, L'\0');
                    DragQueryFileW(drop, i, wp.data(), len + 1);
                    wp.resize(len);
                    paths.push_back(wide_to_utf8(wp));
                }
                GlobalUnlock(h);
                CloseClipboard();
                if (!paths.empty() && cb.on_local_files_copied) {
                    cb.on_local_files_copied(paths);
                }
                return;
            }
        }
    }

    auto try_global_bytes = [&](UINT fmt, ClipboardFormatType cfmt) -> bool {
        if (!IsClipboardFormatAvailable(fmt)) return false;
        HANDLE h = GetClipboardData(fmt);
        if (!h) return false;
        const size_t sz = GlobalSize(h);
        if (sz == 0 || sz > max_bytes) return false;
        const void* ptr = GlobalLock(h);
        if (!ptr) return false;
        payload.format = cfmt;
        payload.data.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
        GlobalUnlock(h);
        return true;
    };

    // 2. Images: prefer native PNG (preserves alpha), else compress CF_DIBV5 / CF_DIB -> PNG via WIC
    if (s.sync_images) {
        if (cf_png_ && try_global_bytes(cf_png_, ClipboardFormatType::PngImage)) {
            captured = true;
        } else {
            std::vector<uint8_t> raw_dib;
            UINT dib_fmt = IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : (IsClipboardFormatAvailable(CF_DIB) ? CF_DIB : 0);
            if (dib_fmt != 0) {
                HANDLE h = GetClipboardData(dib_fmt);
                if (h) {
                    const size_t sz = GlobalSize(h);
                    const void* ptr = GlobalLock(h);
                    if (ptr && sz > 0 && sz <= max_bytes * 4) {
                        raw_dib.assign(static_cast<const uint8_t*>(ptr), static_cast<const uint8_t*>(ptr) + sz);
                    }
                    if (ptr) GlobalUnlock(h);
                }
            }
            if (!raw_dib.empty()) {
                std::vector<uint8_t> png_bytes;
                if (wic_dib_to_png(raw_dib.data(), raw_dib.size(), png_bytes) && png_bytes.size() <= max_bytes) {
                    payload.format = ClipboardFormatType::PngImage;
                    payload.data = std::move(png_bytes);
                    captured = true;
                } else if (raw_dib.size() <= max_bytes) {
                    payload.format = ClipboardFormatType::DibImage;
                    payload.data = std::move(raw_dib);
                    captured = true;
                }
            }
        }
    }

    if (!captured && s.sync_html_rtf && cf_html_ && try_global_bytes(cf_html_, ClipboardFormatType::Html)) {
        captured = true;
    } else if (!captured && s.sync_html_rtf && cf_rtf_ && try_global_bytes(cf_rtf_, ClipboardFormatType::Rtf)) {
        captured = true;
    } else if (!captured && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (h) {
            const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(h));
            if (wstr) {
                const std::string u8 = wide_to_utf8(wstr);
                GlobalUnlock(h);
                if (!u8.empty() && u8.size() <= max_bytes) {
                    payload.format = ClipboardFormatType::TextUtf8;
                    payload.data.assign(u8.begin(), u8.end());
                    captured = true;
                }
            }
        }
    }
    CloseClipboard();

    if (!captured) return;

    payload.hash_prefix = hash_prefix_64(payload.data.data(), payload.data.size());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (payload.hash_prefix == last_hash_) return;
        last_hash_ = payload.hash_prefix;
    }

    if (cb.on_local_clipboard_changed) {
        cb.on_local_clipboard_changed(payload);
    }
}

void ClipboardSync::apply_remote_clipboard(const ClipboardPayloadMsg& msg) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (msg.hash_prefix == last_hash_) return;
        last_hash_ = msg.hash_prefix;
    }
    if (!hwnd_) return;

    suppress_next_.store(true, std::memory_order_release);
    if (!open_clipboard_retry(static_cast<HWND>(hwnd_))) {
        suppress_next_.store(false, std::memory_order_release);
        return;
    }
    EmptyClipboard();

    auto set_global = [&](UINT fmt, const void* bytes, size_t sz) {
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sz);
        if (!hg) return;
        void* dst = GlobalLock(hg);
        if (dst) {
            std::memcpy(dst, bytes, sz);
            GlobalUnlock(hg);
            SetClipboardData(fmt, hg);
        } else {
            GlobalFree(hg);
        }
    };

    if (msg.format == ClipboardFormatType::TextUtf8) {
        const std::string s(msg.data.begin(), msg.data.end());
        const std::wstring ws = utf8_to_wide(s);
        set_global(CF_UNICODETEXT, ws.c_str(), (ws.size() + 1) * sizeof(wchar_t));
    } else if (msg.format == ClipboardFormatType::Html && cf_html_) {
        set_global(cf_html_, msg.data.data(), msg.data.size());
    } else if (msg.format == ClipboardFormatType::Rtf && cf_rtf_) {
        set_global(cf_rtf_, msg.data.data(), msg.data.size());
    } else if (msg.format == ClipboardFormatType::DibImage) {
        set_global(CF_DIB, msg.data.data(), msg.data.size());
    } else if (msg.format == ClipboardFormatType::PngImage) {
        if (cf_png_) {
            set_global(cf_png_, msg.data.data(), msg.data.size());
        }
        std::vector<uint8_t> dibv5;
        if (wic_png_to_dibv5(msg.data.data(), msg.data.size(), dibv5)) {
            set_global(CF_DIBV5, dibv5.data(), dibv5.size());
        }
    }

    CloseClipboard();
}

void ClipboardSync::set_local_file_drop(const std::vector<std::string>& file_paths) {
    if (file_paths.empty() || !hwnd_) return;

    std::wstring multi_sz;
    for (const auto& p : file_paths) {
        multi_sz += utf8_to_wide(p);
        multi_sz.push_back(L'\0');
    }
    multi_sz.push_back(L'\0');

    const size_t total_bytes = sizeof(DROPFILES) + multi_sz.size() * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GHND, total_bytes);
    if (!hg) return;

    auto* df = static_cast<DROPFILES*>(GlobalLock(hg));
    if (df) {
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES),
                    multi_sz.data(), multi_sz.size() * sizeof(wchar_t));
        GlobalUnlock(hg);

        suppress_next_.store(true, std::memory_order_release);
        if (open_clipboard_retry(static_cast<HWND>(hwnd_))) {
            EmptyClipboard();
            SetClipboardData(CF_HDROP, hg);
            CloseClipboard();
        } else {
            GlobalFree(hg);
            suppress_next_.store(false, std::memory_order_release);
        }
    } else {
        GlobalFree(hg);
    }
}

} // namespace desklink
