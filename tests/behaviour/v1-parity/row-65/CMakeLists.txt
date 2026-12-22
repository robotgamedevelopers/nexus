# v1 parity, PORTS row 65 (main #1859): one Linux hotkey owner for setup and the window.
# Standalone or add_subdirectory'd:  cmake -S tests/behaviour/v1-parity/row-65 -B <build> && ctest --test-dir <build>
#   v1_parity_row65_v1  the fixture against v1's src/linux_hotkey.h (legacy tree): expected to pass.
#   v1_parity_row65_v2  the fixture against v2's core/window/hotkey_owner.h: fails on v2 today, where that decision
#                       does not exist (registered as a test that fails, naming what is missing).
cmake_minimum_required(VERSION 3.20)
if(NOT DEFINED PROJECT_NAME)
    project(v1_parity_row65 CXX)
    enable_testing()
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(row65_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
set(row65_fixture "${row65_root}/tests/fixtures/v1-parity/row-65")

add_executable(v1_parity_row65_v1 "${CMAKE_CURRENT_LIST_DIR}/row65_hotkey_owner_test.cpp")
target_compile_definitions(v1_parity_row65_v1 PRIVATE NEXUS_ROW65_V1)
target_include_directories(v1_parity_row65_v1 PRIVATE "${row65_root}/src")
add_test(NAME v1_parity_row65_v1 COMMAND v1_parity_row65_v1 "${row65_fixture}")

if(EXISTS "${row65_root}/core/window/hotkey_owner.h")
    add_executable(v1_parity_row65_v2 "${CMAKE_CURRENT_LIST_DIR}/row65_hotkey_owner_test.cpp")
    target_include_directories(v1_parity_row65_v2 PRIVATE "${row65_root}/core")
    add_test(NAME v1_parity_row65_v2 COMMAND v1_parity_row65_v2 "${row65_fixture}")
else()
    add_test(NAME v1_parity_row65_v2 COMMAND "${CMAKE_COMMAND}" -E echo
             "MISSING on v2: core/window/hotkey_owner.h (one hotkey owner decision shared by setup and core/window/linux.cpp)")
    set_tests_properties(v1_parity_row65_v2 PROPERTIES FAIL_REGULAR_EXPRESSION "MISSING on v2")
endif()
set_tests_properties(v1_parity_row65_v1 PROPERTIES LABELS "v1-parity;behaviour")
set_tests_properties(v1_parity_row65_v2 PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
