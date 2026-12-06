# nexus core (docs/design/nexus-2.md, "nexus core"): the kernel of nexus 2, layers 1-7 unified in one standalone
# build with nothing of the rest of nexus. Plain C++17 (and vendored C99 BearSSL aes_ct64), warnings as errors on
# every compiler; links only the OS and C/C++ standard libraries (build_unit_core_inputs fails on anything else).
# Non-test/non-vendored/non-generated lines stay under core/budget.txt (build_unit_core_size).
#
#   cmake -S core -B build/core && cmake --build build/core && ctest --test-dir build/core
#
# Options:
#   NEXUS_CORE_TESTS   unit, functional, and check tests (ON unless cross-compiling)
#   NEXUS_CORE_MODELS  TLA+ model, witness, and trace checks (requires java and TLA2TOOLS_JAR)
cmake_minimum_required(VERSION 3.20)
project(nexus_core LANGUAGES C CXX)
if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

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
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check (the nightly)" OFF)

if(MSVC)
    set(core_warnings /W4 /WX /permissive- /utf-8)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(core_strict_enum_warnings -Wswitch-enum)
    else()
        set(core_strict_enum_warnings /w44061 /w44062)
    endif()
else()
    set(core_warnings -Wall -Wextra -Wpedantic -Werror)
    set(core_strict_enum_warnings -Wswitch-enum)
endif()

# ---- Layer 1: platform ----

if(WIN32)
    set(platform_os platform/win32.cpp)
else()
    set(platform_os platform/posix.cpp)
endif()
add_library(nexus_core_platform STATIC platform/platform.h platform/internal.h platform/common.cpp ${platform_os})
target_include_directories(nexus_core_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_platform PRIVATE ${core_warnings})
if(WIN32)
    # advapi32: owner-only security descriptor on named pipes.
    target_link_libraries(nexus_core_platform PUBLIC advapi32)
endif()

# ---- Layer 2: boot and fallback core ----

add_library(nexus_core_boot STATIC boot/boot.h boot/boot.cpp)
target_link_libraries(nexus_core_boot PUBLIC nexus_core_platform)
target_compile_options(nexus_core_boot PRIVATE ${core_warnings})

# ---- Layer 3: core record and config ----

add_library(nexus_core_record STATIC record/record.h record/record.cpp)
target_include_directories(nexus_core_record PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/gen)
target_link_libraries(nexus_core_record PUBLIC nexus_core_platform)
target_compile_options(nexus_core_record PRIVATE ${core_warnings})

# ---- Vendored constant-time AES (BearSSL 0.6 aes_ct64, MIT license) ----

add_library(nexus_core_bearssl STATIC
    vendor/bearssl/src/codec/dec32le.c
    vendor/bearssl/src/codec/enc32le.c
    vendor/bearssl/src/symcipher/aes_ct64.c
    vendor/bearssl/src/symcipher/aes_ct64_enc.c
    vendor/bearssl/src/symcipher/aes_ct64_dec.c
    vendor/bearssl/src/symcipher/aes_ct64_cbcenc.c
    vendor/bearssl/src/symcipher/aes_ct64_cbcdec.c
    vendor/bearssl/src/symcipher/aes_ct64_ctr.c
    vendor/bearssl/src/symcipher/aes_ct64_ctrcbc.c)
target_include_directories(nexus_core_bearssl PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/bearssl/inc
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/bearssl/src)
target_compile_definitions(nexus_core_bearssl PRIVATE BR_LE_UNALIGNED=0 BR_BE_UNALIGNED=0)
if(MSVC)
    target_compile_options(nexus_core_bearssl PRIVATE /W2)
else()
    target_compile_options(nexus_core_bearssl PRIVATE -Wall -Wextra)
endif()

# ---- Layer 4 primitive: constant-time AES-OCB3 ----

add_library(nexus_core_crypto STATIC
    crypto/crypto.h
    crypto/internal.h
    crypto/aes.cpp
    crypto/ocb.cpp)
target_include_directories(nexus_core_crypto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_crypto PRIVATE ${core_warnings})
target_link_libraries(nexus_core_crypto PRIVATE nexus_core_bearssl)

# ---- Layer 4: post-quantum connection (AES-256-OCB + SSP over UDP + ssh PQ bootstrap) ----

add_library(nexus_core_link STATIC link/link.h link/socket.cpp link/bootstrap.cpp link/codec.cpp link/session.cpp)
target_link_libraries(nexus_core_link PUBLIC nexus_core_platform nexus_core_crypto)
target_compile_options(nexus_core_link PRIVATE ${core_warnings})
if(WIN32)
    target_link_libraries(nexus_core_link PUBLIC ws2_32)
endif()

# ---- Layer 5: held processes ----

add_library(nexus_core_held STATIC held/held.h held/held.cpp)
target_link_libraries(nexus_core_held PUBLIC nexus_core_boot)
target_compile_options(nexus_core_held PRIVATE ${core_warnings})

# ---- Generated schema tables for Layer 6 (core/schema/Core.schema -> core/gen/) ----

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

# ---- Layer 7: application supervisor + concrete L3/L4/L5/L6 Core adapters ----

add_library(nexus_core_supervisor STATIC
    supervisor/supervisor.h
    supervisor/store.cpp
    supervisor/supervisor.cpp
    supervisor/adapters.h
    supervisor/adapters.cpp)
target_link_libraries(nexus_core_supervisor PUBLIC
    nexus_core_boot
    nexus_core_record
    nexus_core_held
    nexus_core_interface
    nexus_core_link)
target_compile_options(nexus_core_supervisor PRIVATE ${core_warnings})

# ---- Layer 8: OS window, input, surface presenter & frame-boundary switch ----

set(window_sources window/window.h window/internal.h window/presenter.cpp window/headless.cpp)
if(APPLE)
    list(APPEND window_sources window/apple.mm)
elseif(WIN32)
    list(APPEND window_sources window/win32.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    list(APPEND window_sources window/linux.cpp)
endif()
add_library(nexus_core_window STATIC ${window_sources})
if(APPLE)
    set_source_files_properties(window/apple.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
endif()
target_link_libraries(nexus_core_window PUBLIC nexus_core_platform nexus_core_interface nexus_core_supervisor)
target_include_directories(nexus_core_window PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_window PRIVATE ${core_warnings} ${core_strict_enum_warnings})
if(APPLE)
    if(IOS)
        target_link_libraries(nexus_core_window PUBLIC
            "-framework UIKit" "-framework QuartzCore" "-framework IOSurface"
            "-framework CoreGraphics" "-framework Foundation")
    else()
        target_link_libraries(nexus_core_window PUBLIC
            "-framework AppKit" "-framework QuartzCore" "-framework IOSurface"
            "-framework CoreGraphics" "-framework Foundation")
    endif()
elseif(WIN32)
    target_link_libraries(nexus_core_window PUBLIC user32 gdi32 dxgi dcomp)
endif()

# Check every library core links. Anything forbidden (including Prax) fails the build.
include(cmake/core_inputs.cmake)
foreach(tgt
        nexus_core_platform nexus_core_boot nexus_core_record
        nexus_core_bearssl nexus_core_crypto nexus_core_link
        nexus_core_held nexus_core_schema nexus_core_interface nexus_core_supervisor nexus_core_window)
    core_check_link_libraries(${tgt})
endforeach()

# The probe: calls every layer L1-L7 of core.
add_executable(nexus_core_probe tests/probe.cpp)
target_link_libraries(nexus_core_probe PRIVATE nexus_core_supervisor nexus_core_window)
target_compile_options(nexus_core_probe PRIVATE ${core_warnings})
core_add_inputs_check(nexus_core_probe)

# Core's own lines against budget.txt.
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
