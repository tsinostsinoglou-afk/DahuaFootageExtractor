cmake_minimum_required(VERSION 3.20)
project(DahuaFootageExtractor VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static MSVC runtime (/MT) so the executable needs zero VCRUNTIME DLLs on target PCs
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(FetchContent)

# 1. Dear ImGui
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.5
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

# 2. nlohmann/json (header-only)
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.11.3
    GIT_SHALLOW    TRUE
)
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_MakeAvailable(nlohmann_json)

# 3. stb (stb_image.h)
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        master
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(stb)

set(IMGUI_SOURCES
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
)

set(APP_SOURCES
    src/main.cpp
    src/config.cpp
    src/http_client.cpp
    src/dahua.cpp
    src/process_util.cpp
    src/video.cpp
    src/jobs.cpp
    src/live.cpp
    src/texture.cpp
    src/ui.cpp
    src/app.rc
)

add_executable(DahuaFootageExtractor WIN32
    ${APP_SOURCES}
    ${IMGUI_SOURCES}
)

target_include_directories(DahuaFootageExtractor PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${stb_SOURCE_DIR}
)

target_compile_definitions(DahuaFootageExtractor PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _CRT_SECURE_NO_WARNINGS
)

if(MSVC)
    target_compile_options(DahuaFootageExtractor PRIVATE /W3 /utf-8 /EHsc)
    target_link_options(DahuaFootageExtractor PRIVATE /SUBSYSTEM:WINDOWS /ENTRY:wWinMainCRTStartup)
else()
    target_compile_options(DahuaFootageExtractor PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_link_options(DahuaFootageExtractor PRIVATE -static -static-libgcc -static-libstdc++ -municode)
endif()

target_link_libraries(DahuaFootageExtractor PRIVATE
    nlohmann_json::nlohmann_json
    d3d11
    dxgi
    d3dcompiler
    winhttp
    shell32
    ole32
    comdlg32
    dwmapi
    advapi32
)
