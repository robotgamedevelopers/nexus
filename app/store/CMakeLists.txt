# Engine Layer A2: Transactional Store (docs/design/nexus-2-layers.md, "A2 Store").
# Standalone, fast-building C++17 library with zero UI, Prax, Python, PostgreSQL, or Redis dependency.
#
#   cmake -S app/store -B build/a2 && cmake --build build/a2 && ctest --test-dir build/a2
#
cmake_minimum_required(VERSION 3.20)
project(nexus_app_store LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(APP_STORE_TESTS "Build and register app/store unit and functional tests" ${tests_default})
option(APP_STORE_MODELS "Register app/store TLA+ model and trace checks (requires java and TLA2TOOLS_JAR)" OFF)
option(APP_STORE_TLC_UNCAPPED "No ctest TIMEOUT on TLA+ model checks" OFF)
option(APP_STORE_FUZZ "Build app/store LibFuzzer target under fuzz/" OFF)
if(APP_STORE_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(app_store_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
    else()
        set(app_store_warnings /W4 /WX /permissive- /utf-8 /external:anglebrackets /external:W0 /w44061 /w44062)
    endif()
else()
    set(app_store_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
endif()

if(WIN32)
    set(store_os_fs win32_fs.cpp)
else()
    set(store_os_fs posix_fs.cpp)
endif()

add_library(nexus_app_store STATIC
    status.h
    codec.h
    codec.cpp
    schema.h
    schema.cpp
    fs.h
    fs.cpp
    mem_fs.cpp
    ${store_os_fs}
    journal.h
    journal.cpp
    store.h
    store.cpp
    compaction.cpp
    snapshot_stream.h
    snapshot_stream.cpp
)
target_include_directories(nexus_app_store PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_app_store PRIVATE ${app_store_warnings})

include(cmake/app_store_inputs.cmake)
app_store_check_link_libraries(nexus_app_store)

add_executable(app_store_probe tests/probe.cpp)
target_link_libraries(app_store_probe PRIVATE nexus_app_store)
target_compile_options(app_store_probe PRIVATE ${app_store_warnings})
if(NOT APP_STORE_FUZZ)
    app_store_add_inputs_check(app_store_probe)
endif()

if(APP_STORE_TESTS OR APP_STORE_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(APP_STORE_MODELS)
    add_subdirectory(models)
endif()
if(APP_STORE_FUZZ)
    add_subdirectory(fuzz)
endif()
