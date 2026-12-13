cmake_minimum_required(VERSION 3.20)
project(MeteorTrack LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)

# SatDump SDK location (uses the installed SatDump binaries, headers, and plugins)
set(SATDUMP_ROOT "C:/Program Files/SatDump" CACHE PATH "Path to SatDump installation")

if(NOT EXISTS "${SATDUMP_ROOT}/include/satdump/init.h")
    message(FATAL_ERROR "SatDump SDK not found at ${SATDUMP_ROOT}. Set -DSATDUMP_ROOT=...")
endif()

# Ensure ABI compatibility with satdump_core.dll (built with Release /MD CRT)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
    add_compile_definitions(
        _CRT_SECURE_NO_WARNINGS
        _USE_MATH_DEFINES
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        BUILD_ZIQ
        SOURCE_PATH_SIZE=0
        SATDUMP_SDK_ROOT="${SATDUMP_ROOT}"
    )
    add_compile_options(/bigobj /EHsc /utf-8)
endif()

# ------------------------------------------------------------------------------
# 1. Gpredict SGP4/SDP4 Orbital Propagation Engine (from github.com/csete/gpredict)
# ------------------------------------------------------------------------------
add_library(gpredict_sgpsdp STATIC
    third_party/gpredict_sgpsdp/sgp4sdp4.c
    third_party/gpredict_sgpsdp/sgp_in.c
    third_party/gpredict_sgpsdp/sgp_math.c
    third_party/gpredict_sgpsdp/sgp_obs.c
    third_party/gpredict_sgpsdp/sgp_time.c
    third_party/gpredict_sgpsdp/solar.c
)
target_include_directories(gpredict_sgpsdp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/gpredict_sgpsdp"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat"
)
if(MSVC)
    target_compile_options(gpredict_sgpsdp PRIVATE /W0)
endif()

# ------------------------------------------------------------------------------
# 2. Core shared library (Gpredict tracker + App config + SatDump Meteor receiver)
# ------------------------------------------------------------------------------
add_library(meteortrack_core STATIC
    src/app_config.cpp
    src/gpredict_tracker.cpp
    src/meteor_receiver.cpp
    src/safe_file_source.cpp
    src/spectrum_waterfall.cpp
)
target_include_directories(meteortrack_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/gpredict_sgpsdp"
    "${SATDUMP_ROOT}/include/satdump"
    "${SATDUMP_ROOT}/include/satdump/imgui"
)
target_link_libraries(meteortrack_core PUBLIC
    gpredict_sgpsdp
    "${SATDUMP_ROOT}/bin/satdump_core.lib"
    winhttp
    comdlg32
)

# ------------------------------------------------------------------------------
# 3. Unified Desktop Application (MeteorTrack.exe)
# ------------------------------------------------------------------------------
add_executable(MeteorTrack
    src/main.cpp
    src/ui_dashboard.cpp
    src/comm_pipeline_viz.cpp
    third_party/imgui_backends/imgui_impl_win32.cpp
    third_party/imgui_backends/imgui_impl_opengl3.cpp
)
target_include_directories(MeteorTrack PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui_backends"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat"
    "${SATDUMP_ROOT}/include/satdump"
    "${SATDUMP_ROOT}/include/satdump/imgui"
)
target_link_libraries(MeteorTrack PRIVATE
    meteortrack_core
    opengl32
    gdi32
    user32
    shell32
    comdlg32
    imm32
    dwmapi
)

# ------------------------------------------------------------------------------
# 4. Automated Verification Suite (MeteorTrackTests.exe)
# ------------------------------------------------------------------------------
add_executable(MeteorTrackTests
    src/tests/test_engine.cpp
)
target_include_directories(MeteorTrackTests PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat"
    "${SATDUMP_ROOT}/include/satdump"
    "${SATDUMP_ROOT}/include/satdump/imgui"
)
target_link_libraries(MeteorTrackTests PRIVATE
    meteortrack_core
)
