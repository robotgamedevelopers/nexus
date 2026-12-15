# v1-parity behaviour test: the board (README.md beside the cases: tests/fixtures/v1-parity/board/).
#
# Builds standalone against app/ (cmake -S tests/behaviour/v1-parity/board -B <build>), or as a subdirectory of a tree
# that already has the nexus_app_broker target. Not yet registered in the main tree's ctest: that is one line outside
# this card's paths (the report's "for Stella").
cmake_minimum_required(VERSION 3.20)
if(NOT TARGET nexus_app_broker)
    project(nexus_board_parity LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(NEXUS_APP_TESTS OFF CACHE BOOL "" FORCE)
    set(NEXUS_APP_MODELS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../../app nexus_app_build EXCLUDE_FROM_ALL)
    enable_testing()
endif()

set(_board_cases "${CMAKE_CURRENT_LIST_DIR}/../../../fixtures/v1-parity/board/cases.json")
add_executable(board_parity_test board_parity_test.cpp board_surface.cpp)
target_link_libraries(board_parity_test PRIVATE nexus_app_broker)
target_compile_definitions(board_parity_test PRIVATE NEXUS_BOARD_CASES="${_board_cases}")
add_test(NAME v1_parity_board COMMAND board_parity_test "${_board_cases}")
set_tests_properties(v1_parity_board PROPERTIES LABELS "v1-parity")
