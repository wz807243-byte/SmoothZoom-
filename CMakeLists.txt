cmake_minimum_required(VERSION 3.20)
project(SmoothZoom VERSION 1.6.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Core platform-independent library (math, pinch/app-zoom kinematics, debouncing, matching, config, logging)
add_library(smoothzoom_core STATIC
    src/core/logger.cpp
    src/core/config.cpp
    src/core/process_watcher.cpp
    src/input/wheel_debouncer.cpp
    src/zoom/zoom_controller.cpp
    src/zoom/pinch_controller.cpp
    src/zoom/app_zoom_controller.cpp
    src/zoom/window_target.cpp
)

target_include_directories(smoothzoom_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if (WIN32)
    target_link_libraries(smoothzoom_core PUBLIC user32)
endif()

if (MINGW)
    target_compile_options(smoothzoom_core PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wno-sign-conversion
        $<$<CONFIG:Release>:-O2 -ffunction-sections -fdata-sections>
    )
elseif (MSVC)
    target_compile_options(smoothzoom_core PRIVATE /W4 /utf-8)
endif()

# Main Windows GUI application (zero console window)
add_executable(SmoothZoom WIN32
    src/main.cpp
    src/zoom/display_info.cpp
    src/zoom/magnification_backend.cpp
    src/zoom/dxgi_gpu_backend.cpp
    src/zoom/touch_pinch_backend.cpp
    src/zoom/app_zoom_backend.cpp
    src/zoom/zoom_engine.cpp
    src/input/input_hook.cpp
    src/app/tray_app.cpp
    resources/app.rc
)

target_link_libraries(SmoothZoom PRIVATE
    smoothzoom_core
    user32
    gdi32
    shell32
    dwmapi
    advapi32
    comdlg32
)

target_compile_definitions(SmoothZoom PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A000006
    SMOOTHZOOM_VERSION="${PROJECT_VERSION}"
)

if (MINGW)
    target_compile_options(SmoothZoom PRIVATE
        -Wall -Wextra -Wpedantic -Wno-missing-field-initializers
        $<$<CONFIG:Release>:-O2 -ffunction-sections -fdata-sections>
    )
    # Static link MinGW C++ runtime for zero external DLL dependency and fast cold start
    target_link_options(SmoothZoom PRIVATE
        -municode
        -static
        -static-libgcc
        -static-libstdc++
        $<$<CONFIG:Release>:-s -Wl,--gc-sections>
    )
elseif (MSVC)
    target_compile_options(SmoothZoom PRIVATE /W4 /utf-8)
endif()

# Unit test suite
enable_testing()

add_executable(smoothzoom_tests
    tests/test_core.cpp
)

target_link_libraries(smoothzoom_tests PRIVATE
    smoothzoom_core
)

if (MINGW)
    target_compile_options(smoothzoom_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_link_options(smoothzoom_tests PRIVATE -static -static-libgcc -static-libstdc++)
endif()

add_test(NAME SmoothZoomCoreTests COMMAND smoothzoom_tests)
