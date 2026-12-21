# v1-parity behaviour test: the board (README.md beside the cases: tests/fixtures/v1-parity/board/).
#
# Build against the unified engine, either standalone or as part of the v1 parity suite.
cmake_minimum_required(VERSION 3.20)
if(NOT TARGET nexus_app_engine)
    project(nexus_board_parity LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(NEXUS_APP_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_MODELS OFF CACHE BOOL "" FORCE)
    set(NEXUS_UNIFIED_ENGINE ON)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../../app nexus_app_build EXCLUDE_FROM_ALL)
    enable_testing()
endif()

set(_board_cases "${CMAKE_CURRENT_LIST_DIR}/../../../fixtures/v1-parity/board/cases.json")
add_executable(board_parity_test board_parity_test.cpp board_surface.cpp)
target_link_libraries(board_parity_test PRIVATE nexus_app_engine)
target_compile_definitions(board_parity_test PRIVATE NEXUS_BOARD_CASES="${_board_cases}")
add_test(NAME v1_parity_board COMMAND board_parity_test "${_board_cases}")
set_tests_properties(v1_parity_board PROPERTIES LABELS "v1-parity")
add_test(NAME board_current_v1 COMMAND board_parity_test --current-v1 "${_board_cases}")
set_tests_properties(board_current_v1 PROPERTIES LABELS "behaviour")
