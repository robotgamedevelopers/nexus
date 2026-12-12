# nexus embed, part B (app/embed_wall/): the OS wall and egress proxy for a game AI's harness CLI, on macOS and Linux.
# Standalone C++17 subtree over app/wall, warnings as errors.
#
#   ctest -L unit        the decisions as data: egress policy, plans, the seccomp program run by a BPF interpreter,
#                        the connect gate's decision, the leak scan's forms (no sockets, no clock)
#   ctest -L functional  real sockets and the real wall: the egress proxy end to end, and the refusal probe (a shell
#                        write, a read outside the session, a fetch to another address) under the wall, each checked by
#                        an outside oracle, after the same probe unwalled shows every act would have succeeded
#
# embed_wall_model_run is built but not registered: it drives a real harness CLI and model (by hand or nightly).
cmake_minimum_required(VERSION 3.20)
project(nexus_app_embed_wall LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NEXUS_EMBED_WALL_TESTS "Build and register app/embed_wall unit and functional tests" ON)

if(MSVC)
    message(FATAL_ERROR "app/embed_wall is the macOS and Linux wall; Windows has none yet")
endif()
set(embed_wall_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)

if(NOT TARGET nexus_app_wall)
    set(NEXUS_WALL_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../wall ${CMAKE_CURRENT_BINARY_DIR}/app_wall)
endif()

find_package(Threads REQUIRED)

add_library(nexus_app_embed_wall STATIC
    embed_wall.h
    egress.h
    egress.cpp
    egress_proxy.h
    egress_proxy.cpp
    plan.h
    plan.cpp
    leak_scan.h
    leak_scan.cpp
    spawn_internal.h
    spawn_posix.cpp
    wrap.cpp
)
target_include_directories(nexus_app_embed_wall PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(nexus_app_embed_wall PUBLIC nexus_app_wall Threads::Threads)
target_compile_options(nexus_app_embed_wall PRIVATE ${embed_wall_warnings})

# The Linux exec helper (part A's launch hook puts it in front of the CLI); built everywhere, needed on Linux.
add_executable(nexus-embed-wall-exec tools/exec_main.cpp)
target_link_libraries(nexus-embed-wall-exec PRIVATE nexus_app_embed_wall)
target_compile_options(nexus-embed-wall-exec PRIVATE ${embed_wall_warnings})

if(NEXUS_EMBED_WALL_TESTS)
    enable_testing()
    set(embed_wall_test_includes ${CMAKE_CURRENT_SOURCE_DIR}/tests ${CMAKE_CURRENT_SOURCE_DIR}/../wall/tests)

    add_executable(embed_wall_unit tests/unit.cpp)
    target_link_libraries(embed_wall_unit PRIVATE nexus_app_embed_wall)
    target_compile_options(embed_wall_unit PRIVATE ${embed_wall_warnings})
    target_include_directories(embed_wall_unit PRIVATE ${embed_wall_test_includes})
    add_test(NAME embed_wall_unit COMMAND embed_wall_unit)
    set_tests_properties(embed_wall_unit PROPERTIES LABELS unit TIMEOUT 60)

    # The refusal probe: the binary run under the wall. No model, no credentials.
    add_executable(embed_wall_probe tests/probe.cpp)
    target_compile_options(embed_wall_probe PRIVATE ${embed_wall_warnings})

    add_executable(embed_wall_functional tests/functional.cpp tests/support.cpp)
    target_link_libraries(embed_wall_functional PRIVATE nexus_app_embed_wall)
    target_compile_options(embed_wall_functional PRIVATE ${embed_wall_warnings})
    target_include_directories(embed_wall_functional PRIVATE ${embed_wall_test_includes})
    add_dependencies(embed_wall_functional embed_wall_probe nexus-embed-wall-exec)
    add_test(NAME embed_wall_proxy COMMAND embed_wall_functional proxy)
    add_test(NAME embed_wall_refusal_probe
             COMMAND embed_wall_functional probe $<TARGET_FILE:embed_wall_probe> $<TARGET_FILE:nexus-embed-wall-exec>)
    set_tests_properties(embed_wall_proxy embed_wall_refusal_probe PROPERTIES LABELS functional TIMEOUT 120)

    # Through the seam: part A's libnexus with this wall as its launch hook, on part A's fake harness.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/../embed/CMakeLists.txt)
        if(NOT TARGET nexus_static)
            set(NEXUS_EMBED_TESTS ON CACHE BOOL "" FORCE)
            set(NEXUS_EMBED_MODELS OFF CACHE BOOL "" FORCE)
            add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../embed ${CMAKE_CURRENT_BINARY_DIR}/app_embed)
        endif()
        add_library(nexus_embed_wall_hook STATIC hook.h hook.cpp)
        target_include_directories(nexus_embed_wall_hook PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
                                                             ${CMAKE_CURRENT_SOURCE_DIR}/../embed/include)
        target_link_libraries(nexus_embed_wall_hook PUBLIC nexus_app_embed_wall)
        target_compile_options(nexus_embed_wall_hook PRIVATE ${embed_wall_warnings})

        add_executable(embed_wall_hook_e2e tests/hook_e2e.cpp tests/support.cpp)
        target_link_libraries(embed_wall_hook_e2e PRIVATE nexus_embed_wall_hook nexus_static)
        target_compile_options(embed_wall_hook_e2e PRIVATE ${embed_wall_warnings})
        target_include_directories(embed_wall_hook_e2e PRIVATE ${embed_wall_test_includes})
        add_dependencies(embed_wall_hook_e2e embed_fake_harness nexus-embed-wall-exec)
        add_test(NAME embed_wall_hook_e2e
                 COMMAND embed_wall_hook_e2e $<TARGET_FILE:embed_fake_harness> $<TARGET_FILE:nexus-embed-wall-exec>)
        set_tests_properties(embed_wall_hook_e2e PROPERTIES LABELS functional TIMEOUT 300)
    endif()

    # By hand or nightly: a real harness and model under the wall (see tests/model_run.cpp).
    add_executable(embed_wall_model_run tests/model_run.cpp tests/support.cpp)
    target_link_libraries(embed_wall_model_run PRIVATE nexus_app_embed_wall)
    target_compile_options(embed_wall_model_run PRIVATE ${embed_wall_warnings})
    target_include_directories(embed_wall_model_run PRIVATE ${embed_wall_test_includes})
endif()
