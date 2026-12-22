# v1 parity acceptance test, PORTS row 52 (v1.0.72, PR #1764). Not added to the top-level build on purpose: it is
# expected to fail until row 52 is ported. A port adds it from app/edges (or the top level) with:
#   add_subdirectory(${CMAKE_SOURCE_DIR}/tests/behaviour/v1-parity/row-52 ...)
# and supplies row52_adapter.h (see the test's head) plus a link to the config repository's library.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_row52 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

get_filename_component(row52_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
add_executable(row52_startup_push_deferral_test row52_startup_push_deferral_test.cpp)
target_include_directories(row52_startup_push_deferral_test PRIVATE "${row52_repo_root}")
if(TARGET nexus_app_edges_config_repo)
    target_link_libraries(row52_startup_push_deferral_test PRIVATE nexus_app_edges_config_repo)
endif()

enable_testing()
add_test(NAME v1_parity_row52_startup_push_deferral
         COMMAND row52_startup_push_deferral_test
                 "${row52_repo_root}/tests/fixtures/v1-parity/row-52/cases.tsv"
                 "${CMAKE_CURRENT_BINARY_DIR}/row52-scratch")
set_tests_properties(v1_parity_row52_startup_push_deferral PROPERTIES LABELS "v1-parity;behaviour;v1-parity-expected-fail")
