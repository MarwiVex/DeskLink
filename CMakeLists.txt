cmake_minimum_required(VERSION 3.24)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(DeskLink VERSION 2.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32)
    message(FATAL_ERROR "DeskLink currently targets Windows 10/11 only.")
endif()

include(FetchContent)

# 1. nlohmann/json
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)

# 2. Xiph Opus (ultra-low-latency audio codec)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING  OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_STATIC_RUNTIME ON CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    opus
    GIT_REPOSITORY https://github.com/xiph/opus.git
    GIT_TAG        v1.5.2
    GIT_SHALLOW    TRUE
)

# 3. Dear ImGui
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.8
    GIT_SHALLOW    TRUE
)

FetchContent_MakeAvailable(nlohmann_json opus imgui)

# Build Dear ImGui static library (Win32 + DirectX 11)
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_compile_definitions(imgui PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(imgui PUBLIC d3d11 dxgi dwmapi)
if(MINGW)
    target_link_libraries(imgui PUBLIC d3dcompiler)
endif()

# Core static library (all non-UI engine modules, shared with unit tests)
add_library(desklink_core STATIC
    src/common/logger.cpp
    src/common/config.cpp
    src/common/win_utils.cpp
    src/crypto/crypto_engine.cpp
    src/crypto/identity_store.cpp
    src/protocol/serializer.cpp
    src/topology/monitor_info.cpp
    src/topology/topology_engine.cpp
    src/network/telemetry.cpp
    src/network/mdns.cpp
    src/network/network_monitor.cpp
    src/network/discovery.cpp
    src/network/transport.cpp
    src/network/peer_manager.cpp
    src/input/input_hook.cpp
    src/input/input_injector.cpp
    src/input/cursor_overlay.cpp
    src/audio/audio_codec.cpp
    src/audio/jitter_buffer.cpp
    src/audio/audio_capture.cpp
    src/audio/audio_playback.cpp
    src/audio/audio_engine.cpp
    src/transfer/wic_png.cpp
    src/transfer/clipboard_sync.cpp
    src/transfer/file_transfer.cpp
    src/transfer/edge_drag_drop.cpp
    src/service/session_agent.cpp
    src/service/win_service.cpp
    src/core/desklink_app.cpp
)

target_include_directories(desklink_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(desklink_core PUBLIC
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
)

if(MSVC)
    target_compile_options(desklink_core PUBLIC /W4 /utf-8 /EHsc /permissive-)
endif()

if(MINGW)
    find_library(SAS_LIB NAMES sas PATHS "C:/Windows/System32")
    if(NOT SAS_LIB)
        set(SAS_LIB "C:/Windows/System32/sas.dll")
    endif()
    target_link_options(desklink_core PUBLIC -static -static-libgcc -static-libstdc++)
    set(MINGW_EXTRA_LIBS ksuser uuid)
else()
    set(SAS_LIB sas)
    set(MINGW_EXTRA_LIBS)
endif()

target_link_libraries(desklink_core PUBLIC
    opus
    nlohmann_json::nlohmann_json
    ws2_32
    iphlpapi
    bcrypt
    crypt32
    windowscodecs
    ole32
    oleaut32
    shlwapi
    avrt
    mmdevapi
    d3d11
    dxgi
    dwmapi
    shcore
    shell32
    advapi32
    wtsapi32
    powrprof
    ${SAS_LIB}
    ${MINGW_EXTRA_LIBS}
    winmm
    hid
    comdlg32
    user32
    gdi32
)

# Main executable (Win32 GUI + CLI support)
add_executable(DeskLink WIN32
    src/ui/ui_window.cpp
    src/ui/tab_topology.cpp
    src/ui/tab_audio.cpp
    src/ui/tab_input.cpp
    src/ui/tab_transfer.cpp
    src/ui/tab_network.cpp
    src/ui/tab_system.cpp
    src/main.cpp
    resources/desklink.rc
    resources/desklink.manifest
)

if(MSVC)
    target_compile_options(DeskLink PRIVATE /W4 /utf-8 /EHsc /permissive-)
endif()

target_link_libraries(DeskLink PRIVATE
    desklink_core
    imgui
)
if(MINGW)
    target_link_options(DeskLink PRIVATE -municode)
endif()

# Unit and integration tests
enable_testing()

set(DESKLINK_TESTS
    test_ring_buffer
    test_crypto
    test_protocol
    test_topology
    test_audio
    test_mesh_loopback
    test_mdns
    test_clipboard_png
    test_input_state
)

foreach(TEST_NAME ${DESKLINK_TESTS})
    add_executable(${TEST_NAME} tests/${TEST_NAME}.cpp)
    if(MSVC)
        target_compile_options(${TEST_NAME} PRIVATE /W4 /utf-8 /EHsc /permissive-)
    endif()
    target_link_libraries(${TEST_NAME} PRIVATE desklink_core)
    add_test(NAME ${TEST_NAME} COMMAND ${TEST_NAME})
endforeach()
