#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dwmapi.h>

#include "ui/ui_window.h"
#include "ui/i18n.h"
#include "audio/audio_playback.h"
#include "common/logger.h"
#include "common/win_utils.h"

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

#include <algorithm>
#include <cstdio>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace desklink {

namespace {
constexpr UINT WM_TRAY_ICON = WM_APP + 100;
constexpr UINT ID_TRAY_OPEN = 1001;
constexpr UINT ID_TRAY_CURSOR_LOCK = 1002;
constexpr UINT ID_TRAY_MUTE_AUDIO = 1003;
constexpr UINT ID_TRAY_LOCK_ALL = 1004;
constexpr UINT ID_TRAY_EXIT = 1005;

ID3D11Device* g_pd3dDevice = nullptr;
ID3D11DeviceContext* g_pd3dDeviceContext = nullptr;
IDXGISwapChain* g_pSwapChain = nullptr;
ID3D11RenderTargetView* g_mainRenderTargetView = nullptr;
UINT g_resize_w = 0;
UINT g_resize_h = 0;
bool g_minimized_to_tray = false;
bool g_should_exit = false;
bool g_swap_chain_occluded = false;
bool g_dpi_rebuild_pending = false;
float g_dpi_scale = 1.0f;
float g_pending_dpi_scale = 1.0f;
DeskLinkApp* g_ui_app = nullptr;

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (g_pSwapChain && SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer) {
        g_pd3dDevice->CreateRenderTargetView(pBackBuffer, nullptr, &g_mainRenderTargetView);
        pBackBuffer->Release();
    }
}

void CleanupRenderTarget() {
    if (g_mainRenderTargetView) {
        g_mainRenderTargetView->Release();
        g_mainRenderTargetView = nullptr;
    }
}

bool try_create_swapchain(HWND hWnd, D3D_DRIVER_TYPE driver_type, DXGI_SWAP_EFFECT swap_effect) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = (swap_effect == DXGI_SWAP_EFFECT_FLIP_DISCARD) ? 0u : DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = swap_effect;

    D3D_FEATURE_LEVEL featureLevel{};
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    const HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, driver_type, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    return SUCCEEDED(res);
}

bool CreateDeviceD3D(HWND hWnd) {
    // Prefer modern FLIP_DISCARD on hardware, fall back cleanly to DISCARD / WARP
    bool ok = try_create_swapchain(hWnd, D3D_DRIVER_TYPE_HARDWARE, DXGI_SWAP_EFFECT_FLIP_DISCARD);
    if (!ok) {
        ok = try_create_swapchain(hWnd, D3D_DRIVER_TYPE_HARDWARE, DXGI_SWAP_EFFECT_DISCARD);
    }
    if (!ok) {
        ok = try_create_swapchain(hWnd, D3D_DRIVER_TYPE_WARP, DXGI_SWAP_EFFECT_DISCARD);
    }
    if (!ok) return false;
    CreateRenderTarget();
    return g_mainRenderTargetView != nullptr;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

bool recreate_d3d_device(HWND hwnd) {
    ImGui_ImplDX11_Shutdown();
    CleanupDeviceD3D();
    if (!CreateDeviceD3D(hwnd)) {
        log_error("Failed to recreate D3D11 device after DXGI device lost/reset");
        return false;
    }
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);
    return true;
}

void add_tray_icon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_ICON;
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    const std::wstring tip = utf8_to_wide(tr("tray.tooltip"));
    wcsncpy_s(nid.szTip, tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void remove_tray_icon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void show_tray_menu(HWND hwnd) {
    POINT pt{};
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, utf8_to_wide(tr("tray.open")).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool locked = g_ui_app && g_ui_app->is_cursor_locked();
    AppendMenuW(menu, MF_STRING | (locked ? MF_CHECKED : 0), ID_TRAY_CURSOR_LOCK, utf8_to_wide(tr("tray.cursor_lock")).c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_MUTE_AUDIO, utf8_to_wide(tr("tray.mute_audio")).c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_LOCK_ALL, utf8_to_wide(tr("tray.lock_all")).c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, utf8_to_wide(tr("tray.exit")).c_str());

    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

void apply_dark_theme(float dpi_scale) {
    ImGuiStyle style;
    ImGui::StyleColorsDark(&style);
    style.WindowRounding = 0.0f;
    style.FrameRounding = 6.0f;
    style.ChildRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 6.0f;
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);

    if (dpi_scale > 0.0f && dpi_scale != 1.0f) {
        style.ScaleAllSizes(dpi_scale);
    }

    auto& c = style.Colors;
    c[ImGuiCol_WindowBg] = ImVec4(0.07f, 0.08f, 0.11f, 1.00f);
    c[ImGuiCol_ChildBg] = ImVec4(0.10f, 0.11f, 0.15f, 1.00f);
    c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.16f, 0.21f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.22f, 0.29f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.13f, 0.45f, 0.72f, 0.85f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.18f, 0.56f, 0.86f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.10f, 0.38f, 0.62f, 1.00f);
    c[ImGuiCol_Tab] = ImVec4(0.11f, 0.13f, 0.18f, 1.00f);
    c[ImGuiCol_TabHovered] = ImVec4(0.18f, 0.52f, 0.80f, 0.80f);
    c[ImGuiCol_TabSelected] = ImVec4(0.15f, 0.48f, 0.76f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.16f, 0.44f, 0.68f, 0.75f);
    c[ImGuiCol_CheckMark] = ImVec4(0.22f, 0.74f, 0.97f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.22f, 0.74f, 0.97f, 1.00f);

    ImGui::GetStyle() = style;
}

void rebuild_imgui_fonts(float dpi_scale) {
    ImGuiIO& io = ImGui::GetIO();
    io.Fonts->Clear();

    // Load Segoe UI typography with Latin Extended glyphs (accents/ñ), fallback to ProggyClean
    static const ImWchar latin_ranges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin Supplement
        0x0100, 0x017F, // Latin Extended-A
        0x2013, 0x2026, // Dashes, ellipsis
        0,
    };
    const float font_px = std::clamp(16.5f * dpi_scale, 10.0f, 64.0f);
    const wchar_t* segoe_path = L"C:\\Windows\\Fonts\\segoeui.ttf";
    if (GetFileAttributesW(segoe_path) != INVALID_FILE_ATTRIBUTES) {
        if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", font_px, nullptr, latin_ranges)) {
            io.Fonts->AddFontDefault();
        }
    } else {
        io.Fonts->AddFontDefault();
    }
    io.Fonts->Build();
}

LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) {
        return true;
    }

    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            g_minimized_to_tray = true;
            ShowWindow(hWnd, SW_HIDE);
            return 0;
        }
        g_resize_w = static_cast<UINT>(LOWORD(lParam));
        g_resize_h = static_cast<UINT>(HIWORD(lParam));
        return 0;
    case WM_DPICHANGED: {
        const UINT new_dpi = HIWORD(wParam);
        if (new_dpi > 0) {
            g_pending_dpi_scale = static_cast<float>(new_dpi) / 96.0f;
            g_dpi_rebuild_pending = true;
        }
        const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
        if (suggested) {
            SetWindowPos(hWnd, nullptr,
                         suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_CLOSE:
        g_minimized_to_tray = true;
        ShowWindow(hWnd, SW_HIDE);
        return 0;
    case WM_TRAY_ICON:
        if (lParam == WM_LBUTTONDBLCLK || lParam == WM_LBUTTONUP) {
            g_minimized_to_tray = false;
            ShowWindow(hWnd, SW_SHOW);
            ShowWindow(hWnd, SW_RESTORE);
            SetForegroundWindow(hWnd);
        } else if (lParam == WM_RBUTTONUP) {
            show_tray_menu(hWnd);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_TRAY_OPEN:
            g_minimized_to_tray = false;
            ShowWindow(hWnd, SW_SHOW);
            ShowWindow(hWnd, SW_RESTORE);
            SetForegroundWindow(hWnd);
            break;
        case ID_TRAY_CURSOR_LOCK:
            if (g_ui_app) g_ui_app->set_cursor_locked(!g_ui_app->is_cursor_locked());
            break;
        case ID_TRAY_MUTE_AUDIO:
            if (g_ui_app) {
                auto c = g_ui_app->config_copy();
                c.audio.enabled = !c.audio.enabled;
                g_ui_app->update_config(c);
            }
            break;
        case ID_TRAY_LOCK_ALL:
            if (g_ui_app) g_ui_app->trigger_lock_all();
            break;
        case ID_TRAY_EXIT:
            g_should_exit = true;
            PostQuitMessage(0);
            break;
        }
        return 0;
    case WM_DROPFILES:
        if (g_ui_app) {
            HDROP drop = reinterpret_cast<HDROP>(wParam);
            const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            std::vector<std::string> paths;
            for (UINT i = 0; i < count; ++i) {
                const UINT len = DragQueryFileW(drop, i, nullptr, 0);
                std::wstring ws(len + 1, L'\0');
                DragQueryFileW(drop, i, ws.data(), len + 1);
                ws.resize(len);
                paths.push_back(wide_to_utf8(ws));
            }
            DragFinish(drop);
            if (!paths.empty()) {
                const auto peers = g_ui_app->peer_manager().peers();
                for (const auto& p : peers) {
                    if (p.state == PeerConnectionState::Connected) {
                        g_ui_app->send_files_to_peer(p.id, paths, true);
                        break;
                    }
                }
            }
        }
        return 0;
    case WM_DESTROY:
        g_should_exit = true;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}
} // namespace

bool slider_float_debounced(const char* label, float* v, float v_min, float v_max,
                            const char* format, UiState::SliderDraft& draft) {
    const uint32_t id = static_cast<uint32_t>(ImGui::GetID(label));
    float display_val = (draft.active_id == id) ? draft.float_val : *v;
    ImGui::SliderFloat(label, &display_val, v_min, v_max, format ? format : "%.3f");
    if (ImGui::IsItemActive()) {
        draft.active_id = id;
        draft.float_val = display_val;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        *v = display_val;
        if (draft.active_id == id) draft.active_id = 0;
        return true;
    }
    if (draft.active_id == id && !ImGui::IsItemActive()) {
        draft.active_id = 0;
    }
    return false;
}

bool slider_int_debounced(const char* label, int* v, int v_min, int v_max,
                          const char* format, UiState::SliderDraft& draft) {
    const uint32_t id = static_cast<uint32_t>(ImGui::GetID(label));
    int display_val = (draft.active_id == id) ? draft.int_val : *v;
    ImGui::SliderInt(label, &display_val, v_min, v_max, format ? format : "%d");
    if (ImGui::IsItemActive()) {
        draft.active_id = id;
        draft.int_val = display_val;
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        *v = display_val;
        if (draft.active_id == id) draft.active_id = 0;
        return true;
    }
    if (draft.active_id == id && !ImGui::IsItemActive()) {
        draft.active_id = 0;
    }
    return false;
}

UiWindow::UiWindow(DeskLinkApp& app) : app_(app) {
    g_ui_app = &app;
    set_ui_language(app_.config_copy().language);
}

UiWindow::~UiWindow() {
    stop_device_refresh_worker();
    if (g_ui_app == &app_) {
        g_ui_app = nullptr;
    }
}

void UiWindow::start_device_refresh_worker() {
    if (enum_thread_.joinable()) return;
    enum_stop_.store(false, std::memory_order_release);
    enum_thread_ = std::thread([this]() {
        while (!enum_stop_.load(std::memory_order_acquire)) {
            {
                std::unique_lock<std::mutex> lk(devices_mutex_);
                devices_cv_.wait(lk, [this]() {
                    return enum_stop_.load(std::memory_order_acquire) || refresh_requested_;
                });
                if (enum_stop_.load(std::memory_order_acquire)) break;
                refresh_requested_ = false;
            }

            auto devs = AudioPlayback::enumerate_render_devices();
            auto procs = enumerate_running_processes();

            {
                std::lock_guard<std::mutex> lk(devices_mutex_);
                bg_audio_devices_ = std::move(devs);
                bg_processes_ = std::move(procs);
                bg_data_ready_ = true;
            }
            enum_in_flight_.store(false, std::memory_order_release);
        }
    });
}

void UiWindow::stop_device_refresh_worker() {
    enum_stop_.store(true, std::memory_order_release);
    devices_cv_.notify_all();
    if (enum_thread_.joinable()) {
        enum_thread_.join();
    }
}

void UiWindow::refresh_devices_async() {
    if (enum_in_flight_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    {
        std::lock_guard<std::mutex> lk(devices_mutex_);
        refresh_requested_ = true;
    }
    devices_cv_.notify_one();
}

void UiWindow::sync_cached_devices() {
    std::unique_lock<std::mutex> lk(devices_mutex_, std::try_to_lock);
    if (!lk.owns_lock() || !bg_data_ready_) {
        return;
    }
    state_.cached_audio_devices = bg_audio_devices_;
    state_.cached_processes = bg_processes_;
    bg_data_ready_ = false;
    state_.devices_loaded = true;
}

int UiWindow::run(bool start_minimized) {
    g_should_exit = false;
    g_minimized_to_tray = false;
    g_swap_chain_occluded = false;
    g_dpi_rebuild_pending = false;
    g_resize_w = 0;
    g_resize_h = 0;

    set_ui_language(app_.config_copy().language);
    start_device_refresh_worker();
    refresh_devices_async();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_CLASSDC;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"DeskLinkMainWindow";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        wc.lpszClassName,
        L"DeskLink - Software KVM & LAN Audio Matrix",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1140, 720,
        nullptr, nullptr, wc.hInstance, nullptr);

    state_.main_hwnd = hwnd;

    UINT initial_dpi = GetDpiForWindow(hwnd);
    if (initial_dpi == 0) initial_dpi = 96;
    g_dpi_scale = static_cast<float>(initial_dpi) / 96.0f;
    g_pending_dpi_scale = g_dpi_scale;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        DestroyWindow(hwnd);
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        stop_device_refresh_worker();
        return 1;
    }

    add_tray_icon(hwnd);
    g_minimized_to_tray = start_minimized;
    ShowWindow(hwnd, start_minimized ? SW_HIDE : SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    rebuild_imgui_fonts(g_dpi_scale);
    apply_dark_theme(g_dpi_scale);

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_pd3dDevice, g_pd3dDeviceContext);

    while (!g_should_exit) {
        if (g_minimized_to_tray) {
            MSG msg{};
            if (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            } else {
                break;
            }
            continue;
        }

        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_should_exit = true;
        }
        if (g_should_exit) break;

        if (g_swap_chain_occluded) {
            const HRESULT test_hr = g_pSwapChain->Present(0, DXGI_PRESENT_TEST);
            if (test_hr == DXGI_STATUS_OCCLUDED) {
                Sleep(50);
                continue;
            }
            if (test_hr == DXGI_ERROR_DEVICE_REMOVED || test_hr == DXGI_ERROR_DEVICE_RESET) {
                if (!recreate_d3d_device(hwnd)) {
                    g_should_exit = true;
                    break;
                }
            }
            g_swap_chain_occluded = false;
        }

        if (g_resize_w != 0 && g_resize_h != 0) {
            CleanupRenderTarget();
            const HRESULT resize_hr = g_pSwapChain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            if (resize_hr == DXGI_ERROR_DEVICE_REMOVED || resize_hr == DXGI_ERROR_DEVICE_RESET) {
                if (!recreate_d3d_device(hwnd)) {
                    g_should_exit = true;
                    break;
                }
            } else {
                CreateRenderTarget();
            }
        }

        if (g_dpi_rebuild_pending) {
            g_dpi_rebuild_pending = false;
            g_dpi_scale = g_pending_dpi_scale;
            ImGui_ImplDX11_InvalidateDeviceObjects();
            rebuild_imgui_fonts(g_dpi_scale);
            apply_dark_theme(g_dpi_scale);
            ImGui_ImplDX11_CreateDeviceObjects();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        render_main_ui();

        ImGui::Render();
        const float clear_col[4] = {0.07f, 0.08f, 0.11f, 1.00f};
        g_pd3dDeviceContext->OMSetRenderTargets(1, &g_mainRenderTargetView, nullptr);
        g_pd3dDeviceContext->ClearRenderTargetView(g_mainRenderTargetView, clear_col);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

        const HRESULT present_hr = g_pSwapChain->Present(1, 0);
        if (present_hr == DXGI_STATUS_OCCLUDED) {
            g_swap_chain_occluded = true;
            Sleep(50);
        } else if (present_hr == DXGI_ERROR_DEVICE_REMOVED || present_hr == DXGI_ERROR_DEVICE_RESET) {
            if (!recreate_d3d_device(hwnd)) {
                g_should_exit = true;
            }
        }
    }

    stop_device_refresh_worker();
    remove_tray_icon(hwnd);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    state_.main_hwnd = nullptr;
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

void UiWindow::render_main_ui() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);

    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings;

    ImGui::Begin("DeskLinkRoot", nullptr, flags);

    const auto cfg = app_.config_copy();
    const auto peers = app_.peer_manager().peers();
    int connected_count = 0;
    for (const auto& p : peers) {
        if (p.state == PeerConnectionState::Connected) connected_count++;
    }

    const PeerId focus_id = app_.active_focus_peer();
    const char* focus_label = (focus_id == cfg.network.local_peer_id) ? tr("header.local") : focus_id.c_str();

    // Header status bar
    ImGui::TextColored(ImVec4(0.22f, 0.74f, 0.97f, 1.0f), "DeskLink P2P");
    ImGui::SameLine();
    ImGui::TextDisabled("| %s: %s | %s: %d/%zu | %s: %s",
                        tr("header.host"),
                        cfg.network.hostname.c_str(),
                        tr("header.peers_online"),
                        connected_count, peers.size(),
                        tr("header.focus"),
                        focus_label);

    const std::string lock_lbl = tr_id("header.cursor_lock", "hdr_cursor_lock");
    const std::string lock_all_lbl = tr_id("header.lock_all", "hdr_lock_all");
    const ImGuiStyle& st = ImGui::GetStyle();
    const float cb_w = ImGui::GetFrameHeight() + st.ItemInnerSpacing.x + ImGui::CalcTextSize(tr("header.cursor_lock")).x;
    const float btn_w = ImGui::CalcTextSize(tr("header.lock_all")).x + st.FramePadding.x * 2.0f;
    const float right_w = cb_w + st.ItemSpacing.x + btn_w + st.WindowPadding.x;
    const float target_x = std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - right_w);
    ImGui::SameLine(target_x);

    bool locked = app_.is_cursor_locked();
    if (ImGui::Checkbox(lock_lbl.c_str(), &locked)) {
        app_.set_cursor_locked(locked);
    }
    ImGui::SameLine();
    if (ImGui::Button(lock_all_lbl.c_str())) {
        app_.trigger_lock_all();
    }
    ImGui::Separator();

    if (ImGui::BeginTabBar("DeskLinkTabs")) {
        if (ImGui::BeginTabItem(tr_id("tab.topology", "tab_topology").c_str())) {
            render_tab_topology();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr_id("tab.audio", "tab_audio").c_str())) {
            render_tab_audio();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr_id("tab.input", "tab_input").c_str())) {
            render_tab_input();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr_id("tab.transfer", "tab_transfer").c_str())) {
            render_tab_transfer();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr_id("tab.network", "tab_network").c_str())) {
            render_tab_network();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem(tr_id("tab.system", "tab_system").c_str())) {
            render_tab_system();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::End();
}

} // namespace desklink
