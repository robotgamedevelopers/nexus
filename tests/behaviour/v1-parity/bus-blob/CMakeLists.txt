# v1 parity behaviour test, card bus-blob (bounded bus storage). Standalone: configure this directory alone
#   cmake -S tests/behaviour/v1-parity/bus-blob -B build/bus-blob && cmake --build build/bus-blob -j4
#   ctest --test-dir build/bus-blob --output-on-failure
# or add_subdirectory it from a tree that already has the nexus_app_bus target.
cmake_minimum_required(VERSION 3.20)
project(nexus_v1_parity_bus_blob LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

get_filename_component(nexus_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
if(NOT TARGET nexus_app_bus)
    set(NEXUS_APP_BUS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${nexus_root}/app/bus" app_bus)
endif()

add_executable(bus_blob_parity_test bus_blob_parity_test.cpp)
target_link_libraries(bus_blob_parity_test PRIVATE nexus_app_bus)
target_sources(bus_blob_parity_test PRIVATE ${nexus_root}/app/broker/json.cpp)
target_include_directories(bus_blob_parity_test PRIVATE ${nexus_root})
target_compile_definitions(bus_blob_parity_test PRIVATE
    BUS_BLOB_CASES="${nexus_root}/tests/fixtures/v1-parity/bus-blob/cases.txt")
if(MSVC)
    target_compile_options(bus_blob_parity_test PRIVATE /W4 /WX /permissive- /utf-8)
else()
    target_compile_options(bus_blob_parity_test PRIVATE -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

enable_testing()
add_test(NAME v1_parity_bus_blob COMMAND bus_blob_parity_test)
set_tests_properties(v1_parity_bus_blob PROPERTIES LABELS "behaviour;v1-parity;v1-parity-expected-fail" TIMEOUT 300)
