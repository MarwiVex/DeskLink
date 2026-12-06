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
#include "common/logger.h"
#include "common/win_utils.h"

#include <imgui.h>
#include <imgui_impl_win32.h>
#include <imgui_impl_dx11.h>

#include <algorithm>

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
UINT g_resize_w = 0, g_resize_h = 0;
bool g_minimized_to_tray = false;
bool g_should_exit = false;
DeskLinkApp* g_ui_app = nullptr;

void CreateRenderTarget() {
    ID3D11Texture2D* pBackBuffer = nullptr;
    if (SUCCEEDED(g_pSwapChain->GetBuffer(0, IID_PPV_ARGS(&pBackBuffer))) && pBackBuffer) {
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

bool CreateDeviceD3D(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    D3D_FEATURE_LEVEL featureLevel{};
    const D3D_FEATURE_LEVEL levels[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT res = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
        D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    if (res == DXGI_ERROR_UNSUPPORTED) {
        res = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2,
            D3D11_SDK_VERSION, &sd, &g_pSwapChain, &g_pd3dDevice, &featureLevel, &g_pd3dDeviceContext);
    }
    if (FAILED(res)) return false;
    CreateRenderTarget();
    return true;
}

void CleanupDeviceD3D() {
    CleanupRenderTarget();
    if (g_pSwapChain) { g_pSwapChain->Release(); g_pSwapChain = nullptr; }
    if (g_pd3dDeviceContext) { g_pd3dDeviceContext->Release(); g_pd3dDeviceContext = nullptr; }
    if (g_pd3dDevice) { g_pd3dDevice->Release(); g_pd3dDevice = nullptr; }
}

void add_tray_icon(HWND hwnd) {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY_ICON;
    nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wcscpy_s(nid.szTip, L"DeskLink - Software KVM & LAN Audio");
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
    AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN, L"Open DeskLink");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    const bool locked = g_ui_app && g_ui_app->is_cursor_locked();
    AppendMenuW(menu, MF_STRING | (locked ? MF_CHECKED : 0), ID_TRAY_CURSOR_LOCK, L"Cursor Lock");
    AppendMenuW(menu, MF_STRING, ID_TRAY_MUTE_AUDIO, L"Toggle Remote Audio Mute");
    AppendMenuW(menu, MF_STRING, ID_TRAY_LOCK_ALL, L"Lock All PCs");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");

    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

void apply_dark_theme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 6.0f;
    style.ChildRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 6.0f;
    style.FramePadding = ImVec2(10.0f, 6.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);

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

UiWindow::UiWindow(DeskLinkApp& app) : app_(app) {
    g_ui_app = &app;
}

int UiWindow::run(bool start_minimized) {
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

    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));

    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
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

    // Load Segoe UI typography with Latin Extended glyphs (accents/ñ), fallback to ProggyClean
    static const ImWchar latin_ranges[] = {
        0x0020, 0x00FF, // Basic Latin + Latin Supplement
        0x0100, 0x017F, // Latin Extended-A
        0x2013, 0x2026, // Dashes, ellipsis
        0,
    };
    const wchar_t* segoe_path = L"C:\\Windows\\Fonts\\segoeui.ttf";
    if (GetFileAttributesW(segoe_path) != INVALID_FILE_ATTRIBUTES) {
        if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 16.5f, nullptr, latin_ranges)) {
            io.Fonts->AddFontDefault();
        }
    } else {
        io.Fonts->AddFontDefault();
    }

    apply_dark_theme();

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

        if (g_resize_w != 0 && g_resize_h != 0) {
            CleanupRenderTarget();
            g_pSwapChain->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_w = g_resize_h = 0;
            CreateRenderTarget();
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

        g_pSwapChain->Present(1, 0);
    }

    remove_tray_icon(hwnd);
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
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

    // Header status bar
    ImGui::TextColored(ImVec4(0.22f, 0.74f, 0.97f, 1.0f), "DeskLink P2P");
    ImGui::SameLine();
    ImGui::TextDisabled("| Host: %s | Peers Online: %d/%zu | Focus: %s",
                        cfg.network.hostname.c_str(),
                        connected_count, peers.size(),
                        app_.active_focus_peer() == cfg.network.local_peer_id ? "LOCAL" : app_.active_focus_peer().c_str());

    ImGui::SameLine(ImGui::GetWindowWidth() - 280.0f);
    bool locked = app_.is_cursor_locked();
    if (ImGui::Checkbox("Cursor Lock", &locked)) {
        app_.set_cursor_locked(locked);
    }
    ImGui::SameLine();
    if (ImGui::Button("Lock All PCs")) {
        app_.trigger_lock_all();
    }
    ImGui::Separator();

    if (ImGui::BeginTabBar("DeskLinkTabs")) {
        if (ImGui::BeginTabItem("Topology 2D")) {
            render_tab_topology();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Audio Matrix")) {
            render_tab_audio();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Input & Hotkeys")) {
            render_tab_input();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Clipboard & Files")) {
            render_tab_transfer();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Network & Telemetry")) {
            render_tab_network();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("System")) {
            render_tab_system();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::End();
}

} // namespace desklink
