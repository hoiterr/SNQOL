# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.20)
project(VXNQR_SnowRunner_QoL LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

# Shared ImGui core (third-party; no extra warning flags)
add_library(imgui_core STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
)
target_include_directories(imgui_core SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui"
)

# Shared pure C++20 mod core (reused by all host test harnesses for ~2s incremental builds)
add_library(sr_qol_core STATIC
    src/text.cpp
    src/level_loader.cpp
    src/road_graph.cpp
    src/progression.cpp
    src/logistics.cpp
    src/ui.cpp
)
target_include_directories(sr_qol_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_include_directories(sr_qol_core SYSTEM PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)
target_link_libraries(sr_qol_core PUBLIC
    imgui_core
    Threads::Threads
)

set(SR_QOL_WARN_FLAGS)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    list(APPEND SR_QOL_WARN_FLAGS -Wall -Wextra -Wno-unused-parameter)
endif()

target_compile_options(sr_qol_core PRIVATE ${SR_QOL_WARN_FLAGS})

# Host test harness: headless ImGui software rasterizer + Passes 4-6 regression suite
add_executable(snapshot
    tools/snapshot.cpp
)
target_link_libraries(snapshot PRIVATE sr_qol_core)
target_compile_options(snapshot PRIVATE ${SR_QOL_WARN_FLAGS})

# Host test harness: Horizon road-routing, progression, telemetry, and UI suite
add_executable(test_horizon
    tools/test_horizon.cpp
)
target_link_libraries(test_horizon PRIVATE sr_qol_core)
target_compile_options(test_horizon PRIVATE ${SR_QOL_WARN_FLAGS})

# Ensure assert() checks remain active in host test harnesses even under Release/RelWithDebInfo
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(snapshot PRIVATE -UNDEBUG)
    target_compile_options(test_horizon PRIVATE -UNDEBUG)
endif()

enable_testing()

add_test(
    NAME snapshot
    COMMAND snapshot "${CMAKE_CURRENT_BINARY_DIR}/ctest_snapshots"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_horizon
    COMMAND test_horizon "${CMAKE_CURRENT_BINARY_DIR}/horizon_preview.png"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
