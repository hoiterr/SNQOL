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

# Shared pure C++20 mod core (reused by all host test harnesses for fast incremental builds)
add_library(sr_qol_core STATIC
    src/text.cpp
    src/level_loader.cpp
    src/config_schema.cpp
    src/road_graph.cpp
    src/progression.cpp
    src/copilot_advisors.cpp
    src/logistics.cpp
    src/logistics/supply_index.cpp
    src/logistics/onboard_ledger.cpp
    src/logistics/tracked_solver.cpp
    src/logistics/opportunities.cpp
    src/logistics/route_optimizer.cpp
    src/logistics/campaign_planner.cpp
    src/ui_theme.cpp
    src/board_nav.cpp
    src/gamepad_input.cpp
    src/ui.cpp
    src/ui/primitives.cpp
    src/ui/minimap.cpp
    src/ui/compass_bar.cpp
    src/ui/cargo_bay.cpp
    src/ui/stopped_drawer.cpp
    src/ui/dispatch_board.cpp
    src/ui/toasts.cpp
    src/game/ssl_schema.cpp
    src/game/sig_scan.cpp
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

function(sr_add_host_test TARGET_NAME SOURCE_FILE)
    add_executable(${TARGET_NAME} "${SOURCE_FILE}")
    target_link_libraries(${TARGET_NAME} PRIVATE sr_qol_core)
    target_compile_options(${TARGET_NAME} PRIVATE ${SR_QOL_WARN_FLAGS})
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${TARGET_NAME} PRIVATE -UNDEBUG)
    endif()
endfunction()

sr_add_host_test(snapshot tools/snapshot.cpp)
sr_add_host_test(test_horizon tools/test_horizon.cpp)
sr_add_host_test(test_safety tools/test_safety.cpp)
sr_add_host_test(test_ui_theme tools/test_ui_theme.cpp)
sr_add_host_test(test_config_keyboard tools/test_config_keyboard.cpp)
sr_add_host_test(test_game_resolvers tools/test_game_resolvers.cpp)
sr_add_host_test(test_copilot_advisors tools/test_copilot_advisors.cpp)
sr_add_host_test(test_invariants tools/test_invariants.cpp)
sr_add_host_test(test_data_integrity tools/test_data_integrity.cpp)
sr_add_host_test(test_planner_invariants tools/test_planner_invariants.cpp)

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

add_test(
    NAME test_safety
    COMMAND test_safety
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_ui_theme
    COMMAND test_ui_theme
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_config_keyboard
    COMMAND test_config_keyboard
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_game_resolvers
    COMMAND test_game_resolvers
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_copilot_advisors
    COMMAND test_copilot_advisors
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_invariants
    COMMAND test_invariants
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_data_integrity
    COMMAND test_data_integrity
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(
    NAME test_planner_invariants
    COMMAND test_planner_invariants
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
)
