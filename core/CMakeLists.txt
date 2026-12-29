# nexus core (docs/design/nexus-2.md, "nexus core"): the kernel of nexus 2, built alone, with nothing of the rest of
# nexus. Plain C++17 (and vendored C99 for BearSSL aes_ct64), no compiler extensions, warnings as errors on every
# compiler; it links the OS and the C and C++ standard libraries and nothing else (build_unit_core_inputs below fails
# the build on anything else).
# .github/workflows/core.yml builds it on every target (core-everywhere).
#
#   cmake -S core -B build/core && cmake --build build/core && ctest --test-dir build/core
#
# Options:
#   NEXUS_CORE_TESTS   the unit and functional tests (ON unless cross-compiling)
#   NEXUS_CORE_MODELS  the TLA+ checks: each model, its reversed witnesses, and the code's trace checks (needs java and
#                      TLA2TOOLS_JAR; refused at configure when either is missing)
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
option(NEXUS_CORE_FUZZ "Build core's LibFuzzer targets under core/fuzz" OFF)
if(NEXUS_CORE_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()
# The nightly (core-models-v2 in main's nightly.yml) has no time limit: with this on, no model check has a ctest TIMEOUT.
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check (the nightly)" OFF)
# Each trace check runs its walk at seeds 1..NEXUS_CORE_TRACE_SEEDS; the nightly gives 40 (v2-models.yml).
set(NEXUS_CORE_TRACE_SEEDS 3 CACHE STRING "Seeds per core trace check (1..N)")

if(MSVC)
    add_compile_options(/MP)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        set(core_warnings /W4 /WX /permissive- /utf-8 -Wswitch-enum)
        set(schema_warnings /W4 /WX /permissive- /utf-8 /wd4305 -Wno-switch-enum)
    else()
        set(core_warnings /W4 /WX /permissive- /utf-8 /external:anglebrackets /external:W0 /w44061 /w44062)
        set(schema_warnings /W4 /WX /permissive- /utf-8 /wd4305 /wd4061 /wd4062)
    endif()
else()
    set(core_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
    set(schema_warnings -Wall -Wextra -Wpedantic -Werror -Wno-switch-enum)
endif()

# ---- Layer 1: the platform ----

if(WIN32)
    set(platform_os platform/win32.cpp)
else()
    set(platform_os platform/posix.cpp)
endif()
add_library(nexus_core_platform STATIC platform/platform.h platform/internal.h platform/handoff.h platform/common.cpp ${platform_os})
target_include_directories(nexus_core_platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_platform PRIVATE ${core_warnings})
if(WIN32)
    # advapi32: the owner-only security descriptor on the named pipes.
    target_link_libraries(nexus_core_platform PUBLIC advapi32)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(nexus_core_platform PUBLIC Threads::Threads)
endif()

# ---- Crypto primitives (SHA-256/512, SHAKE, Ed25519, ML-DSA-65, constant-time AES-256-OCB3) ----

# ---- Layer 2: boot and fallback core ----

add_library(nexus_core_boot STATIC boot/boot.h boot/ordered_stop.h boot/boot.cpp)
target_link_libraries(nexus_core_boot PUBLIC nexus_core_platform nexus_core_crypto)
target_compile_options(nexus_core_boot PRIVATE ${core_warnings})

# ---- Layer 3: core record ----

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

# ---- Vendored RFC 8032 Ed25519 + SHA-512 (Monocypher 4.0.3, BSD-2-Clause OR CC0-1.0) ----

add_library(nexus_core_monocypher STATIC
    vendor/monocypher/src/monocypher.c
    vendor/monocypher/src/optional/monocypher-ed25519.c)
target_include_directories(nexus_core_monocypher PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/monocypher/src
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/monocypher/src/optional)
if(MSVC)
    target_compile_options(nexus_core_monocypher PRIVATE /W2)
else()
    target_compile_options(nexus_core_monocypher PRIVATE -Wall -Wextra)
endif()

# ---- Vendored FIPS 204 ML-DSA-65 + FIPS 202 SHAKE/SHA3 (PQClean clean, CC0-1.0) ----

add_library(nexus_core_pqclean STATIC
    vendor/pqclean/common/fips202.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/ntt.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/packing.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/poly.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/polyvec.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/reduce.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/rounding.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/sign.c
    vendor/pqclean/crypto_sign/ml-dsa-65/clean/symmetric-shake.c)
target_include_directories(nexus_core_pqclean PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pqclean/common
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pqclean/crypto_sign/ml-dsa-65/clean)
if(MSVC)
    target_compile_options(nexus_core_pqclean PRIVATE /W2)
else()
    target_compile_options(nexus_core_pqclean PRIVATE -Wall -Wextra)
endif()

add_library(nexus_core_crypto STATIC
    crypto/pq_sign.h
    crypto/pq_sign.cpp
    crypto/crypto.h
    crypto/internal.h
    crypto/aes.cpp
    crypto/ocb.cpp)
target_include_directories(nexus_core_crypto PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(nexus_core_crypto PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/monocypher/src
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/monocypher/src/optional
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pqclean/common
    ${CMAKE_CURRENT_SOURCE_DIR}/vendor/pqclean/crypto_sign/ml-dsa-65/clean)
target_compile_options(nexus_core_crypto PRIVATE ${core_warnings})
# pq_sign.h names platform::Status and load_trusted_keys reads through core platform: a public dependency.
target_link_libraries(nexus_core_crypto PUBLIC nexus_core_platform PRIVATE nexus_core_bearssl nexus_core_monocypher nexus_core_pqclean)

# ---- Layer 4: the connection (post-quantum AES-256-OCB + SSP over UDP + ssh PQ bootstrap) ----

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

# ---- Generated schema tables (core/schema/Core.schema -> core/gen/) ----

add_library(nexus_core_schema STATIC gen/CoreTable.cpp gen/NexuscoreView.cpp)
target_include_directories(nexus_core_schema PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/gen)
target_compile_options(nexus_core_schema PRIVATE ${schema_warnings})

# ---- Layer 6: core/application interface ----

add_library(nexus_core_interface STATIC interface/interface.h interface/interface.cpp)
target_link_libraries(nexus_core_interface PUBLIC nexus_core_platform nexus_core_schema)
target_compile_options(nexus_core_interface PRIVATE ${core_warnings})
# ---- Layer 7: application supervisor & CLI ----

add_library(nexus_core_supervisor STATIC supervisor/supervisor.h supervisor/store.cpp supervisor/supervisor.cpp supervisor/cli.cpp supervisor/control.cpp)
target_link_libraries(nexus_core_supervisor PUBLIC nexus_core_boot nexus_core_record nexus_core_held nexus_core_interface nexus_core_crypto)
target_compile_options(nexus_core_supervisor PRIVATE ${core_warnings})

# ---- Layer 8: OS window, input, surface presenter & frame-boundary switch ----

set(window_sources window/window.h window/internal.h window/place.h window/place.cpp window/shared_scratch.h window/frame_pacer.h window/presenter.cpp window/headless.cpp
    window/overlay.h window/overlay.cpp window/overlay_launch.h window/overlay_rules.h window/overlay_rules.cpp window/toggle_motion.h window/toggle_motion.cpp)
if(APPLE)
    list(APPEND window_sources window/apple.mm window/apple_clipboard.mm)
    if(NOT IOS)
        list(APPEND window_sources window/apple_text_input.h window/apple_text_input.mm window/apple_overlay.h window/apple_overlay.mm)
        set_source_files_properties(window/apple_text_input.mm window/apple_overlay.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    endif()
elseif(WIN32)
    list(APPEND window_sources window/win32.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    list(APPEND window_sources window/linux.cpp)
endif()
add_library(nexus_core_window STATIC ${window_sources})
if(APPLE)
    set_source_files_properties(window/apple.mm window/apple_clipboard.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(nexus_core_window PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
endif()
target_link_libraries(nexus_core_window PUBLIC nexus_core_platform nexus_core_interface nexus_core_supervisor)
target_include_directories(nexus_core_window PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(nexus_core_window PRIVATE ${core_warnings})
if(APPLE)
    if(IOS)
        target_link_libraries(nexus_core_window PUBLIC
            "-framework UIKit" "-framework QuartzCore" "-framework IOSurface"
            "-framework CoreGraphics" "-framework Foundation")
    else()
        target_link_libraries(nexus_core_window PUBLIC
            "-framework AppKit" "-framework QuartzCore" "-framework IOSurface"
            "-framework CoreGraphics" "-framework Foundation" "-framework Carbon")
    endif()
elseif(WIN32)
    target_link_libraries(nexus_core_window PUBLIC user32 gdi32)
endif()

# ---- Vendored 8x16 VGA font table (MIT u_vga16 + box/block bitmaps) for Layer 9 ----

add_library(nexus_core_rescue_font STATIC vendor/rescue_font/rescue_font.h vendor/rescue_font/rescue_font.c)
target_include_directories(nexus_core_rescue_font PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
if(MSVC)
    target_compile_options(nexus_core_rescue_font PRIVATE /W2)
else()
    target_compile_options(nexus_core_rescue_font PRIVATE -Wall -Wextra)
endif()

# ---- Layer 9: minimal bare-metal rescue view (VT parser, cell grid, banner, 8x16 rasterizer) ----

add_library(nexus_core_rescue STATIC rescue/rescue.h rescue/terminal.h rescue/grid.cpp rescue/vt.cpp rescue/render.cpp rescue/terminal.cpp)
target_link_libraries(nexus_core_rescue PUBLIC nexus_core_platform nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue_font)
target_compile_options(nexus_core_rescue PRIVATE ${core_warnings})
if(MSVC)
    target_compile_definitions(nexus_core_rescue PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# ---- The daemon, `core run`: the supervisor, the window and the rescue view joined (supervisor/daemon.h) ----

add_library(nexus_core_daemon STATIC supervisor/daemon.h supervisor/daemon.cpp supervisor/peer.h supervisor/peer.cpp)
target_link_libraries(nexus_core_daemon PUBLIC nexus_core_boot nexus_core_supervisor nexus_core_rescue)
target_compile_options(nexus_core_daemon PRIVATE ${core_warnings})

# Every library core links, by platform. Anything else, and Prax above all, fails the build.
include(cmake/core_inputs.cmake)
core_check_link_libraries(nexus_core_platform)
core_check_link_libraries(nexus_core_crypto)
core_check_link_libraries(nexus_core_boot)
core_check_link_libraries(nexus_core_record)
core_check_link_libraries(nexus_core_bearssl)
core_check_link_libraries(nexus_core_monocypher)
core_check_link_libraries(nexus_core_pqclean)
core_check_link_libraries(nexus_core_link)
core_check_link_libraries(nexus_core_held)
core_check_link_libraries(nexus_core_schema)
core_check_link_libraries(nexus_core_interface)
core_check_link_libraries(nexus_core_supervisor)
core_check_link_libraries(nexus_core_window)
core_check_link_libraries(nexus_core_rescue_font)
core_check_link_libraries(nexus_core_rescue)
core_check_link_libraries(nexus_core_daemon)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    include(cmake/macos_signing.cmake)
endif()

# The core executable (production daemon `core run <root> <id>` + boot & recovery CLI subcommands).
set(nexus_core_exe_libs nexus_core_crypto nexus_core_boot nexus_core_record nexus_core_link nexus_core_held nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue nexus_core_daemon)
add_executable(nexus_core supervisor/cli_main.cpp)
set_target_properties(nexus_core PROPERTIES OUTPUT_NAME core)
target_link_libraries(nexus_core PRIVATE ${nexus_core_exe_libs})
target_compile_options(nexus_core PRIVATE ${core_warnings})
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    nexus_core_sign_program(nexus_core)
endif()
add_custom_command(TARGET nexus_core POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:nexus_core>" "$<TARGET_FILE_DIR:nexus_core>/nexus-core${CMAKE_EXECUTABLE_SUFFIX}"
    VERBATIM)
if(NOT NEXUS_CORE_FUZZ)
    core_add_inputs_check(nexus_core)
endif()

# macOS single-bundle `Nexus.app` (`Contents/MacOS/Nexus` = pure core linking zero Prax + `Contents/Info.plist` + `nexus.icns`).
# The icon goes in by nexus_core_bundle_resources, in the link step before the signing, never as a bundle source.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_executable(nexus_app MACOSX_BUNDLE supervisor/cli_main.cpp)
    nexus_core_bundle_resources(nexus_app Resources "${CMAKE_CURRENT_SOURCE_DIR}/cmake/nexus.icns")
    set_target_properties(nexus_app PROPERTIES
        OUTPUT_NAME "Nexus"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
        MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/Info.plist.in"
        MACOSX_BUNDLE_EXECUTABLE_NAME "Nexus"
        MACOSX_BUNDLE_GUI_IDENTIFIER "${NEXUS_SIGN_ID}"
        MACOSX_BUNDLE_BUNDLE_NAME "Nexus"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "2.0.0"
        MACOSX_BUNDLE_BUNDLE_VERSION "2.0.0")
    target_link_libraries(nexus_app PRIVATE ${nexus_core_exe_libs})
    target_compile_options(nexus_app PRIVATE ${core_warnings})
    nexus_core_sign_bundle(nexus_app)
    if(NOT NEXUS_CORE_FUZZ)
        core_add_inputs_check(nexus_app)
    endif()
endif()

# Minimal signed cutover application shared module (`application.{dylib,so,dll}`), loaded dynamically by `core app <role>`.
if(NOT IOS)
    # It speaks the interface through core's own interface library, linked in: position-independent code for that.
    set_target_properties(nexus_core_platform nexus_core_schema nexus_core_interface PROPERTIES POSITION_INDEPENDENT_CODE ON)
    add_library(nexus_application_module SHARED cmake/application_stub.cpp)
    target_link_libraries(nexus_application_module PRIVATE nexus_core_interface)
    set_target_properties(nexus_application_module PROPERTIES PREFIX "" OUTPUT_NAME "application")
    target_compile_options(nexus_application_module PRIVATE ${core_warnings})
    if(MSVC)
        target_compile_definitions(nexus_application_module PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_core_sign_program(nexus_application_module)
    endif()
endif()

install(TARGETS nexus_core RUNTIME DESTINATION bin BUNDLE DESTINATION .)
if(NOT IOS)
    install(PROGRAMS "$<TARGET_FILE_DIR:nexus_core>/nexus-core${CMAKE_EXECUTABLE_SUFFIX}" DESTINATION bin)
endif()
# The v2 parent selects the public bundle once it knows whether the unified client exists.
if(TARGET nexus_app AND NOT CMAKE_PROJECT_NAME STREQUAL "nexus_v2")
    install(TARGETS nexus_app BUNDLE DESTINATION .)
endif()
if(NOT IOS)
    install(TARGETS nexus_application_module LIBRARY DESTINATION lib/nexus RUNTIME DESTINATION lib/nexus)
endif()

# The probe: one program that calls every part of core and checks every Status.

add_executable(nexus_core_probe tests/probe.cpp)
target_link_libraries(nexus_core_probe PRIVATE nexus_core_crypto nexus_core_boot nexus_core_record nexus_core_link nexus_core_held nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue)
target_compile_options(nexus_core_probe PRIVATE ${core_warnings})
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    nexus_core_sign_program(nexus_core_probe)
endif()
if(NOT NEXUS_CORE_FUZZ)
    core_add_inputs_check(nexus_core_probe)
endif()

if(NEXUS_CORE_TESTS OR NEXUS_CORE_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_CORE_MODELS)
    add_subdirectory(models)
endif()
if(NEXUS_CORE_FUZZ)
    add_subdirectory(fuzz)
endif()
