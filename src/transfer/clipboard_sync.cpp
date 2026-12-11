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

#include <algorithm>
#include <cstring>
#include <cwchar>

namespace desklink {

ClipboardSync* ClipboardSync::instance_ = nullptr;

namespace {
constexpr UINT WM_CLIP_APPLY_REMOTE = WM_APP + 101;
constexpr UINT WM_CLIP_SET_FILES = WM_APP + 102;
constexpr uint32_t kMaxAutoClipboardMb = 48u;
constexpr uint64_t kLoopSuppressWindowUs = 750'000ULL;

uint64_t hash_prefix_64(const uint8_t* data, size_t len) {
    const auto d = CryptoEngine::sha256(data, len);
    uint64_t v = 0;
    std::memcpy(&v, d.data(), sizeof(v));
    return v;
}

uint64_t hash_file_paths(const std::vector<std::string>& paths) {
    std::string joined;
    for (const auto& p : paths) {
        joined.append(p);
        joined.push_back('\0');
    }
    return hash_prefix_64(reinterpret_cast<const uint8_t*>(joined.data()), joined.size());
}

TransferSettings clamp_transfer_settings(TransferSettings s) {
    s.max_auto_clipboard_mb = std::min<uint32_t>(s.max_auto_clipboard_mb, kMaxAutoClipboardMb);
    return s;
}

bool open_clipboard_retry(HWND hwnd) {
    for (int i = 0; i < 5; ++i) {
        if (OpenClipboard(hwnd)) return true;
        Sleep(10);
    }
    return false;
}

std::string strip_cf_html_to_plain(const std::vector<uint8_t>& data) {
    if (data.empty()) return {};
    const std::string raw(reinterpret_cast<const char*>(data.data()),
                          ::strnlen(reinterpret_cast<const char*>(data.data()), data.size()));
    if (raw.empty()) return {};

    size_t start = raw.find("<!--StartFragment-->");
    size_t end = std::string::npos;
    if (start != std::string::npos) {
        start += 20;
        end = raw.find("<!--EndFragment-->", start);
    } else {
        start = raw.find('<');
        if (start == std::string::npos) return {};
    }
    const std::string frag = (end != std::string::npos && end > start)
        ? raw.substr(start, end - start)
        : raw.substr(start);

    std::string out;
    out.reserve(frag.size());
    bool in_tag = false;
    for (size_t i = 0; i < frag.size(); ++i) {
        const char ch = frag[i];
        if (ch == '<') {
            in_tag = true;
            continue;
        }
        if (ch == '>') {
            in_tag = false;
            continue;
        }
        if (in_tag) continue;
        if (ch == '&') {
            auto match_ent = [&](const char* ent, size_t elen, const char* repl) -> bool {
                if (i + elen <= frag.size() && frag.compare(i, elen, ent) == 0) {
                    out += repl;
                    i += elen - 1;
                    return true;
                }
                return false;
            };
            if (match_ent("&amp;", 5, "&") || match_ent("&lt;", 4, "<") ||
                match_ent("&gt;", 4, ">") || match_ent("&quot;", 6, "\"") ||
                match_ent("&nbsp;", 6, " ")) {
                continue;
            }
        }
        out.push_back(ch);
    }
    return out;
}
} // namespace

ClipboardSync::~ClipboardSync() {
    stop();
}

bool ClipboardSync::start(const TransferSettings& settings, ClipboardCallbacks callbacks) {
    stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        settings_ = clamp_transfer_settings(settings);
        callbacks_ = std::move(callbacks);
        last_hash_ = 0;
        last_applied_hash_ = 0;
        suppress_until_us_ = 0;
        last_local_send_us_ = 0;
    }
    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        pending_remote_.clear();
        pending_file_drops_.clear();
    }

    HANDLE ready_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ready_ev) {
        return false;
    }
    ready_event_ = ready_ev;
    instance_ = this;
    running_.store(true, std::memory_order_release);
    worker_ = std::thread(&ClipboardSync::thread_proc, this);

    WaitForSingleObject(ready_ev, INFINITE);
    CloseHandle(ready_ev);
    ready_event_ = nullptr;

    if (!hwnd_) {
        stop();
        return false;
    }
    return true;
}

void ClipboardSync::stop() {
    running_.store(false, std::memory_order_release);
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (hwnd) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
    if (thread_id_ != 0) {
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    hwnd_ = nullptr;
    thread_id_ = 0;
    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        pending_remote_.clear();
        pending_file_drops_.clear();
    }
    if (instance_ == this) instance_ = nullptr;
}

void ClipboardSync::update_settings(const TransferSettings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    settings_ = clamp_transfer_settings(settings);
}

void ClipboardSync::reset_dedup_state() {
    std::lock_guard<std::mutex> lock(mutex_);
    last_hash_ = 0;
    last_local_send_us_ = 0;
}

LRESULT CALLBACK ClipboardSync::wnd_proc(void* hwnd_ptr, unsigned int msg, uintptr_t wparam, intptr_t lparam) {
    HWND hwnd = static_cast<HWND>(hwnd_ptr);
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lparam);
        if (cs && cs->lpCreateParams) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        }
        return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
    }

    auto* self = reinterpret_cast<ClipboardSync*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self) self = instance_;

    if (msg == WM_CLIPBOARDUPDATE && self) {
        self->handle_clipboard_update();
        return 0;
    }
    if (msg == WM_CLIP_APPLY_REMOTE && self) {
        self->drain_pending_remote();
        return 0;
    }
    if (msg == WM_CLIP_SET_FILES && self) {
        self->drain_pending_file_drops();
        return 0;
    }
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, static_cast<LPARAM>(lparam));
}

void ClipboardSync::thread_proc() {
    thread_id_ = GetCurrentThreadId();
    MSG tmp{};
    PeekMessageW(&tmp, nullptr, WM_USER, WM_USER, PM_NOREMOVE);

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
                                HWND_MESSAGE, nullptr, wc.hInstance, this);
    hwnd_ = hwnd;
    if (hwnd) {
        AddClipboardFormatListener(hwnd);
    }

    if (ready_event_) {
        SetEvent(static_cast<HANDLE>(ready_event_));
    }

    MSG msg{};
    while (running_.load(std::memory_order_acquire) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (hwnd) {
        RemoveClipboardFormatListener(hwnd);
        if (IsWindow(hwnd)) {
            DestroyWindow(hwnd);
        }
        hwnd_ = nullptr;
    }
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

void ClipboardSync::handle_clipboard_update() {
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (!hwnd || !running_.load(std::memory_order_acquire)) return;

    if (GetClipboardOwner() == hwnd) {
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

    if (!open_clipboard_retry(hwnd)) return;

    const uint32_t clamped_mb = std::min<uint32_t>(s.max_auto_clipboard_mb, kMaxAutoClipboardMb);
    const size_t max_bytes = static_cast<size_t>(clamped_mb) * 1024ULL * 1024ULL;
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
                paths.reserve(count);
                for (UINT i = 0; i < count; ++i) {
                    const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                    std::wstring wp(len + 1, L'\0');
                    DragQueryFileW(drop, i, wp.data(), len + 1);
                    wp.resize(len);
                    paths.push_back(wide_to_utf8(wp));
                }
                GlobalUnlock(h);
                CloseClipboard();

                if (!paths.empty()) {
                    const uint64_t hdrop_hash = hash_file_paths(paths);
                    const uint64_t now = qpc_now_us();
                    bool duplicate_or_suppressed = false;
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        if ((now < suppress_until_us_ && hdrop_hash == last_applied_hash_) ||
                            hdrop_hash == last_hash_) {
                            duplicate_or_suppressed = true;
                        } else {
                            last_hash_ = hdrop_hash;
                        }
                    }
                    if (!duplicate_or_suppressed && cb.on_local_files_copied) {
                        cb.on_local_files_copied(paths);
                    }
                }
                return;
            }
        }
    }

    auto try_global_bytes = [&](UINT fmt, ClipboardFormatType cfmt, bool trim_nul) -> bool {
        if (!IsClipboardFormatAvailable(fmt)) return false;
        HANDLE h = GetClipboardData(fmt);
        if (!h) return false;
        const size_t sz = GlobalSize(h);
        if (sz == 0) return false;
        const void* ptr = GlobalLock(h);
        if (!ptr) return false;

        size_t copy_len = sz;
        if (trim_nul) {
            copy_len = ::strnlen(static_cast<const char*>(ptr), sz);
        }

        bool ok = false;
        if (copy_len > 0 && copy_len <= max_bytes) {
            payload.format = cfmt;
            payload.data.assign(static_cast<const uint8_t*>(ptr),
                                static_cast<const uint8_t*>(ptr) + copy_len);
            ok = true;
        }
        GlobalUnlock(h);
        return ok;
    };

    // 2. Images: prefer native PNG (preserves alpha), else compress CF_DIBV5 / CF_DIB -> PNG via WIC
    if (s.sync_images) {
        if (cf_png_ && try_global_bytes(cf_png_, ClipboardFormatType::PngImage, false)) {
            captured = true;
        } else {
            std::vector<uint8_t> raw_dib;
            UINT dib_fmt = IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5
                         : (IsClipboardFormatAvailable(CF_DIB) ? CF_DIB : 0);
            if (dib_fmt != 0) {
                HANDLE h = GetClipboardData(dib_fmt);
                if (h) {
                    const size_t sz = GlobalSize(h);
                    const void* ptr = GlobalLock(h);
                    if (ptr && sz > 0 && sz <= max_bytes * 4) {
                        raw_dib.assign(static_cast<const uint8_t*>(ptr),
                                       static_cast<const uint8_t*>(ptr) + sz);
                    }
                    if (ptr) GlobalUnlock(h);
                }
            }
            if (!raw_dib.empty()) {
                std::vector<uint8_t> png_bytes;
                if (wic_dib_to_png(raw_dib.data(), raw_dib.size(), png_bytes) &&
                    png_bytes.size() <= max_bytes) {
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

    auto read_unicode_text = [&](size_t limit_bytes) -> std::string {
        if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return {};
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (!h) return {};
        const size_t sz = GlobalSize(h);
        const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(h));
        std::string u8;
        if (wstr) {
            const size_t max_wchars = sz / sizeof(wchar_t);
            const size_t wlen = ::wcsnlen(wstr, max_wchars);
            if (wlen > 0 && sz <= limit_bytes * 4) {
                u8 = wide_to_utf8(std::wstring(wstr, wlen));
            }
            GlobalUnlock(h);
        }
        if (u8.size() > limit_bytes) u8.clear();
        return u8;
    };

    if (!captured && s.sync_html_rtf && cf_html_ &&
        try_global_bytes(cf_html_, ClipboardFormatType::Html, true)) {
        payload.plain_text_utf8 = read_unicode_text(max_bytes);
        captured = true;
    } else if (!captured && s.sync_html_rtf && cf_rtf_ &&
               try_global_bytes(cf_rtf_, ClipboardFormatType::Rtf, true)) {
        payload.plain_text_utf8 = read_unicode_text(max_bytes);
        captured = true;
    } else if (!captured) {
        std::string u8 = read_unicode_text(max_bytes);
        if (!u8.empty()) {
            payload.format = ClipboardFormatType::TextUtf8;
            payload.data.assign(u8.begin(), u8.end());
            captured = true;
        }
    }
    CloseClipboard();

    if (!captured) return;

    payload.hash_prefix = hash_prefix_64(payload.data.data(), payload.data.size());
    const uint64_t now = qpc_now_us();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool is_remote_echo =
            (now < suppress_until_us_ && payload.hash_prefix == last_applied_hash_);
        const bool is_dup_burst =
            (payload.hash_prefix == last_hash_ && now >= last_local_send_us_ &&
             (now - last_local_send_us_) < 400'000ULL);
        if (is_remote_echo || is_dup_burst) {
            return;
        }
        last_hash_ = payload.hash_prefix;
        last_local_send_us_ = now;
    }

    if (cb.on_local_clipboard_changed) {
        cb.on_local_clipboard_changed(payload);
    }
}

void ClipboardSync::apply_remote_clipboard(const ClipboardPayloadMsg& msg) {
    if (!running_.load(std::memory_order_acquire)) return;
    if (msg.data.size() > static_cast<size_t>(kMaxAutoClipboardMb) * 1024ULL * 1024ULL) return;

    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (msg.hash_prefix == last_hash_) return;
        last_hash_ = msg.hash_prefix;
        last_applied_hash_ = msg.hash_prefix;
        suppress_until_us_ = qpc_now_us() + kLoopSuppressWindowUs;
        hwnd = static_cast<HWND>(hwnd_);
    }
    if (!hwnd) return;

    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        if (pending_remote_.size() >= 16) {
            pending_remote_.pop_front();
        }
        pending_remote_.push_back(msg);
    }
    PostMessageW(hwnd, WM_CLIP_APPLY_REMOTE, 0, 0);
}

void ClipboardSync::set_local_file_drop(const std::vector<std::string>& file_paths) {
    if (file_paths.empty() || !running_.load(std::memory_order_acquire)) return;

    const uint64_t h = hash_file_paths(file_paths);
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_hash_ = h;
        last_applied_hash_ = h;
        suppress_until_us_ = qpc_now_us() + kLoopSuppressWindowUs;
        hwnd = static_cast<HWND>(hwnd_);
    }
    if (!hwnd) return;

    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        if (pending_file_drops_.size() >= 16) {
            pending_file_drops_.pop_front();
        }
        pending_file_drops_.push_back(file_paths);
    }
    PostMessageW(hwnd, WM_CLIP_SET_FILES, 0, 0);
}

void ClipboardSync::drain_pending_remote() {
    std::deque<ClipboardPayloadMsg> items;
    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        items.swap(pending_remote_);
    }
    for (const auto& msg : items) {
        if (!running_.load(std::memory_order_acquire)) break;
        apply_remote_clipboard_on_thread(msg);
    }
}

void ClipboardSync::drain_pending_file_drops() {
    std::deque<std::vector<std::string>> items;
    {
        std::lock_guard<std::mutex> qlock(queue_mutex_);
        items.swap(pending_file_drops_);
    }
    for (const auto& paths : items) {
        if (!running_.load(std::memory_order_acquire)) break;
        set_local_file_drop_on_thread(paths);
    }
}

void ClipboardSync::apply_remote_clipboard_on_thread(const ClipboardPayloadMsg& msg) {
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (!hwnd) return;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_hash_ = msg.hash_prefix;
        last_applied_hash_ = msg.hash_prefix;
        suppress_until_us_ = qpc_now_us() + kLoopSuppressWindowUs;
    }

    if (!open_clipboard_retry(hwnd)) {
        return;
    }
    EmptyClipboard();

    auto set_global = [&](UINT fmt, const void* bytes, size_t sz) {
        if (!bytes || sz == 0) return;
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sz);
        if (!hg) return;
        void* dst = GlobalLock(hg);
        if (dst) {
            std::memcpy(dst, bytes, sz);
            GlobalUnlock(hg);
            if (!SetClipboardData(fmt, hg)) {
                GlobalFree(hg);
            }
        } else {
            GlobalFree(hg);
        }
    };

    auto set_global_cstr = [&](UINT fmt, const std::vector<uint8_t>& data) {
        if (data.empty()) return;
        const char* raw = reinterpret_cast<const char*>(data.data());
        const size_t len = ::strnlen(raw, data.size());
        if (len == 0) return;
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, len + 1);
        if (!hg) return;
        char* dst = static_cast<char*>(GlobalLock(hg));
        if (dst) {
            std::memcpy(dst, raw, len);
            dst[len] = '\0';
            GlobalUnlock(hg);
            if (!SetClipboardData(fmt, hg)) {
                GlobalFree(hg);
            }
        } else {
            GlobalFree(hg);
        }
    };

    if (msg.format == ClipboardFormatType::TextUtf8) {
        const std::string s(msg.data.begin(), msg.data.end());
        const std::wstring ws = utf8_to_wide(s);
        set_global(CF_UNICODETEXT, ws.c_str(), (ws.size() + 1) * sizeof(wchar_t));
    } else if (msg.format == ClipboardFormatType::Html && cf_html_) {
        set_global_cstr(cf_html_, msg.data);
        const std::string plain = !msg.plain_text_utf8.empty()
            ? msg.plain_text_utf8
            : strip_cf_html_to_plain(msg.data);
        if (!plain.empty()) {
            const std::wstring ws = utf8_to_wide(plain);
            set_global(CF_UNICODETEXT, ws.c_str(), (ws.size() + 1) * sizeof(wchar_t));
        }
    } else if (msg.format == ClipboardFormatType::Rtf && cf_rtf_) {
        set_global_cstr(cf_rtf_, msg.data);
        if (!msg.plain_text_utf8.empty()) {
            const std::wstring ws = utf8_to_wide(msg.plain_text_utf8);
            set_global(CF_UNICODETEXT, ws.c_str(), (ws.size() + 1) * sizeof(wchar_t));
        }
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

void ClipboardSync::set_local_file_drop_on_thread(const std::vector<std::string>& file_paths) {
    HWND hwnd = static_cast<HWND>(hwnd_);
    if (file_paths.empty() || !hwnd) return;

    const uint64_t h = hash_file_paths(file_paths);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_hash_ = h;
        last_applied_hash_ = h;
        suppress_until_us_ = qpc_now_us() + kLoopSuppressWindowUs;
    }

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

        if (open_clipboard_retry(hwnd)) {
            EmptyClipboard();
            if (!SetClipboardData(CF_HDROP, hg)) {
                GlobalFree(hg);
            }
            CloseClipboard();
        } else {
            GlobalFree(hg);
        }
    } else {
        GlobalFree(hg);
    }
}

} // namespace desklink
