cmake_minimum_required(VERSION 3.20)
project(socd_utility LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Statically link the MSVC C/C++ runtime (/MT in Release, /MTd in Debug) so SOCD.exe is standalone.
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

include(FetchContent)

# Fetch Dear ImGui (no built-in CMakeLists.txt, so we compile its sources directly)
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.93.1
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(imgui)

# Fetch nlohmann/json for saving/loading profiles
FetchContent_Declare(
    nlohmann_json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG        v3.12.0
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(nlohmann_json)

# Fetch FreeType for crisp TrueType-hinted font rendering in Dear ImGui
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(
    freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG        VER-2-13-3
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(freetype)

# Build Dear ImGui as a static library with Win32 + DX11 backends + FreeType font loader
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/misc/freetype/imgui_freetype.cpp
)

target_compile_definitions(imgui PUBLIC
    IMGUI_ENABLE_FREETYPE
)

target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
    ${imgui_SOURCE_DIR}/misc/freetype
)

target_link_libraries(imgui PUBLIC
    freetype
)

# Platform-independent core SOCD state machine and config library
add_library(socd_core STATIC
    src/core/socd_engine.cpp
    src/core/config.cpp
)

target_include_directories(socd_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(socd_core PUBLIC
    nlohmann_json::nlohmann_json
)

# Main Win32 GUI executable (no console window)
add_executable(${PROJECT_NAME} WIN32
    src/main.cpp
    src/platform/keyboard_hook.cpp
    src/ui/app_window.cpp
    assets/socd_utility.rc
)

target_link_libraries(${PROJECT_NAME} PRIVATE
    socd_core
    imgui
    d3d11
    dxgi
    dwmapi
    user32
    gdi32
    shell32
    comdlg32
    advapi32
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
)

if(MSVC)
    target_compile_options(socd_core PRIVATE /W4)
    target_compile_options(${PROJECT_NAME} PRIVATE /W4)
    target_link_options(${PROJECT_NAME} PRIVATE /INCREMENTAL:NO)
endif()

set_target_properties(${PROJECT_NAME} PROPERTIES OUTPUT_NAME "SOCD")

# Lightweight unit test executable for the platform-independent core
enable_testing()

add_executable(socd_engine_tests
    tests/socd_engine_tests.cpp
)

target_link_libraries(socd_engine_tests PRIVATE
    socd_core
)

if(MSVC)
    target_compile_options(socd_engine_tests PRIVATE /W4)
endif()

add_test(NAME socd_engine_tests COMMAND socd_engine_tests)