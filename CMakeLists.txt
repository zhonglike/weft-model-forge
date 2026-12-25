cmake_minimum_required(VERSION 3.20)
project(weft-model-forge VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# Third-party dependency gate (WFM-D0 condition 1): every third-party target
# used here must be registered in third_party/LICENSE_MATRIX.md with an
# integration_mode. Registered: nlohmann/json 3.11.3 (MIT, header-only),
# Catch2 3.7.1 (BSL-1.0, test-only).

add_library(wmf_core
  src/types.cpp
  src/hash.cpp
  src/zip.cpp
  src/project_io.cpp
  src/geometry.cpp
  src/validation.cpp
  src/commands.cpp
  src/gltf_io.cpp
  src/ai_access.cpp
  src/view.cpp
  src/protocol.cpp
  src/entry_adapter.cpp
  src/model_ops.cpp
)
target_include_directories(wmf_core PUBLIC include third_party)
if(MSVC)
  # /utf-8: sources are UTF-8; without it MSVC under a non-UTF-8 codepage
  # (e.g. 936) raises C4819, which /WX turns into a build failure.
  target_compile_options(wmf_core PRIVATE /W4 /WX /utf-8)
else()
  target_compile_options(wmf_core PRIVATE -Wall -Wextra -Werror)
endif()

add_executable(wmf-cli apps/wmf_cli/main.cpp)
target_link_libraries(wmf-cli PRIVATE wmf_core)
if(MSVC)
  target_compile_options(wmf-cli PRIVATE /W4 /WX /utf-8)
endif()

add_executable(wmf-mcp apps/wmf_mcp/main.cpp)
target_link_libraries(wmf-mcp PRIVATE wmf_core)
if(MSVC)
  target_compile_options(wmf-mcp PRIVATE /W4 /WX /utf-8)
endif()

add_executable(wmf-view apps/wmf_view/main.cpp)
target_link_libraries(wmf-view PRIVATE wmf_core)
if(MSVC)
  target_compile_options(wmf-view PRIVATE /W4 /WX /utf-8)
  target_link_libraries(wmf-view PRIVATE user32 gdi32)
endif()

# P2-01: unified Lab protocol server (stdio + local socket transports).
add_executable(wmf-protocol apps/wmf_protocol/main.cpp)
target_link_libraries(wmf-protocol PRIVATE wmf_core)
if(MSVC)
  target_compile_options(wmf-protocol PRIVATE /W4 /WX /utf-8)
  target_link_libraries(wmf-protocol PRIVATE advapi32)
else()
  target_compile_options(wmf-protocol PRIVATE -Wall -Wextra -Werror)
endif()

enable_testing()
add_executable(wmf_tests
  tests/test_project.cpp
  tests/test_geometry.cpp
  tests/test_validation.cpp
  tests/test_commands.cpp
  tests/test_gltf.cpp
  tests/test_ai_access.cpp
  tests/test_view.cpp
  tests/test_audit_lock.cpp
  tests/test_integration_c8.cpp
  tests/test_protocol.cpp
  tests/test_entry_unification.cpp
  tests/test_model_ops.cpp
  third_party/catch2/catch_amalgamated.cpp
)
target_include_directories(wmf_tests PRIVATE third_party)
target_compile_definitions(wmf_tests PRIVATE WMF_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(wmf_tests PRIVATE wmf_core)
if(MSVC)
  target_compile_options(wmf_tests PRIVATE /utf-8)
endif()
add_test(NAME wmf_tests COMMAND wmf_tests)

# C8 process-level acceptance drivers (T-08 independent GLB parse, T-14
# crash recovery). Python is a test harness only; the checks themselves
# parse/kill/reopen through real artifacts and processes.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME t08_independent_glb
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/t08_driver.py
            $<TARGET_FILE:wmf-cli> ${CMAKE_CURRENT_BINARY_DIR}/t08_work)
  add_test(NAME t14_crash_recovery
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/crash_recovery_check.py
            $<TARGET_FILE:wmf-cli> ${CMAKE_CURRENT_BINARY_DIR}/t14_work)
  # P2-01 process-level protocol acceptance: real wmf-protocol processes
  # over stdio + local socket, mock_engine client (see driver header).
  add_test(NAME p201_protocol_process
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/p201_protocol_driver.py
            $<TARGET_FILE:wmf-protocol> ${CMAKE_CURRENT_BINARY_DIR}/p201_work)
  # P2-02: Skill method_schemas.json must stay byte-identical to the
  # generated single source of truth (anti-drift).
  add_test(NAME skill_schema_sync
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/skill_schema_sync.py
            $<TARGET_FILE:wmf-cli> ${CMAKE_CURRENT_SOURCE_DIR}/skills/weft-model-forge-ai/method_schemas.json)
  # P2-02 E9: process-level entry unification (real wmf-cli + wmf-mcp
  # processes, mock_engine evidence; see driver header).
  add_test(NAME entry_unification_processes
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/p202_entry_driver.py
            ${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_BINARY_DIR}/p202_work)
endif()
