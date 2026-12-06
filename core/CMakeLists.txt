# nexus core (docs/design/nexus-2.md, "nexus core"): the kernel of nexus 2, built alone, with nothing of the rest of
# nexus. Plain C++17, no compiler extensions, warnings as errors on every compiler; it links the OS and the C and C++
# standard libraries and nothing else (build_unit_core_inputs below fails the build on anything else). Its own lines
# stay under the budget in budget.txt (build_unit_core_size). .github/workflows/core.yml builds it on every target
# (core-everywhere).
#
#   cmake -S core -B build/core && cmake --build build/core && ctest --test-dir build/core
#
# Options:
#   NEXUS_CORE_TESTS   the unit and functional tests (ON unless cross-compiling)
#   NEXUS_CORE_MODELS  the TLA+ checks: each model, its reversed witnesses, and the code's trace checks (needs java and
#                      TLA2TOOLS_JAR; refused at configure when either is missing)
cmake_minimum_required(VERSION 3.20)
project(nexus_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_CORE_TESTS "Build and register core's unit and functional tests" ${tests_default})
option(NEXUS_CORE_MODELS "Register core's TLA+ model checks (needs java and TLA2TOOLS_JAR)" OFF)
# The nightly (core-models-v2 in main's nightly.yml) has no time limit: with this on, no model check has a ctest TIMEOUT.
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check (the nightly)" OFF)

if(MSVC)
    set(core_warnings /W4 /WX /permissive- /utf-8)
else()
    set(core_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

# ---- Layer 1: the platform ----

if(WIN32)
    set(platform_os platform/win32.cpp)
else()
    set(platform_os platform/posix.cpp)
endif()
add_library(nexus_core_platform STATIC platform/platform.h platform/internal.h platform/common.cpp ${platform_os})
target_include_directories(nexus_core_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_platform PRIVATE ${core_warnings})
if(WIN32)
    # advapi32: the owner-only security descriptor on the named pipes.
    target_link_libraries(nexus_core_platform PUBLIC advapi32)
endif()

# ---- Crypto primitives (SHA-256/512, SHAKE, Ed25519, ML-DSA-65) ----

add_library(nexus_core_crypto STATIC crypto/pq_sign.h crypto/pq_sign.cpp)
target_include_directories(nexus_core_crypto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_crypto PRIVATE ${core_warnings})

# ---- Layer 2: boot and fallback core ----

add_library(nexus_core_boot STATIC boot/boot.h boot/boot.cpp)
target_link_libraries(nexus_core_boot PUBLIC nexus_core_platform nexus_core_crypto)
target_compile_options(nexus_core_boot PRIVATE ${core_warnings})

# ---- Layer 3: core record ----

add_library(nexus_core_record STATIC record/record.h record/record.cpp)
target_include_directories(nexus_core_record PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gen)
target_link_libraries(nexus_core_record PUBLIC nexus_core_platform)
target_compile_options(nexus_core_record PRIVATE ${core_warnings})

# ---- Layer 5: held processes ----

add_library(nexus_core_held STATIC held/held.h held/held.cpp)
target_link_libraries(nexus_core_held PUBLIC nexus_core_boot)
target_compile_options(nexus_core_held PRIVATE ${core_warnings})

# ---- Generated schema tables (core/schema/Core.schema -> core/gen/) ----

add_library(nexus_core_schema STATIC gen/CoreTable.cpp gen/NexuscoreView.cpp)
target_include_directories(nexus_core_schema PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gen)
target_compile_options(nexus_core_schema PRIVATE ${core_warnings})
if(MSVC)
    target_compile_options(nexus_core_schema PRIVATE /wd4305)
endif()

# ---- Layer 6: core/application interface ----

add_library(nexus_core_interface STATIC interface/interface.h interface/interface.cpp)
target_link_libraries(nexus_core_interface PUBLIC nexus_core_platform nexus_core_schema)
target_compile_options(nexus_core_interface PRIVATE ${core_warnings})

# ---- Layer 7: application supervisor & CLI ----

add_library(nexus_core_supervisor STATIC supervisor/supervisor.h supervisor/store.cpp supervisor/supervisor.cpp supervisor/cli.cpp)
target_link_libraries(nexus_core_supervisor PUBLIC nexus_core_boot nexus_core_record nexus_core_held nexus_core_interface nexus_core_crypto)
target_compile_options(nexus_core_supervisor PRIVATE ${core_warnings})

# Every library core links, by platform. Anything else, and Prax above all, fails the build.
include(cmake/core_inputs.cmake)
core_check_link_libraries(nexus_core_platform)
core_check_link_libraries(nexus_core_crypto)
core_check_link_libraries(nexus_core_boot)
core_check_link_libraries(nexus_core_record)
core_check_link_libraries(nexus_core_held)
core_check_link_libraries(nexus_core_schema)
core_check_link_libraries(nexus_core_interface)
core_check_link_libraries(nexus_core_supervisor)

# The core executable (boot & recovery CLI subcommands).
add_executable(nexus_core supervisor/cli_main.cpp)
set_target_properties(nexus_core PROPERTIES OUTPUT_NAME core)
target_link_libraries(nexus_core PRIVATE nexus_core_supervisor)
target_compile_options(nexus_core PRIVATE ${core_warnings})
core_add_inputs_check(nexus_core)

# The probe: one program that calls every part of core, so the libraries it loads are core's whole closure.
add_executable(nexus_core_probe tests/probe.cpp)
target_link_libraries(nexus_core_probe PRIVATE nexus_core_crypto nexus_core_boot nexus_core_record nexus_core_held nexus_core_interface nexus_core_supervisor)
target_compile_options(nexus_core_probe PRIVATE ${core_warnings})
core_add_inputs_check(nexus_core_probe)

# Core's own lines against the budget.
add_custom_target(build_unit_core_size ALL
    COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/core_size.cmake
    COMMENT "build_unit_core_size: core's own lines against core/budget.txt"
    VERBATIM)

if(NEXUS_CORE_TESTS OR NEXUS_CORE_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_CORE_MODELS)
    add_subdirectory(models)
endif()
