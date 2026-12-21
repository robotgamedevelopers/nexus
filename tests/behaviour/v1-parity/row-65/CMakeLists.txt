# v1 parity, PORTS row 65 (main #1859): one Linux hotkey owner for setup and the window.
# Standalone or add_subdirectory'd:  cmake -S tests/behaviour/v1-parity/row-65 -B <build> && ctest --test-dir <build>
#   v1_parity_row65_v1  the fixture against v1's src/linux_hotkey.h (legacy tree): expected to pass.
#   v1_parity_row65_v2  the production routing, setup decisions and exact manual steps.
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

add_executable(v1_parity_row65_v2 "${CMAKE_CURRENT_LIST_DIR}/row65_hotkey_owner_test.cpp")
target_include_directories(v1_parity_row65_v2 PRIVATE "${row65_root}/core")
add_test(NAME v1_parity_row65_v2 COMMAND v1_parity_row65_v2 "${row65_fixture}")
set_tests_properties(v1_parity_row65_v1 v1_parity_row65_v2 PROPERTIES LABELS "v1-parity;behaviour")
