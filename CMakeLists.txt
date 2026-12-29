# nexus: one person and several AIs in one window. The window runs on macOS, on 64-bit Windows over Prax's Win32
# backend (NEXUS_WINDOW below), where a native build holds the window's code alone and its link runs inside WSL2
# (NEXUS_SERVER_PARTS, NEXUS_LINK below), and on a Linux desktop over Prax's Wayland backend, where it is off by
# default (-DNEXUS_WINDOW=ON): a Linux configure without it builds and tests the server and the parts without a window.
cmake_minimum_required(VERSION 3.28)

option(NEXUS_V1_LEGACY "Build legacy Nexus v1 targets instead of unified Nexus v2 (core + app + scripts)" OFF)
option(NEXUS_V2_CORE_ONLY "Build Nexus v2 core/ only when top-level app/ and scripts/ are not supported on this target" OFF)

include(cmake/v2_target_guard.cmake)

set(_nexus_pre_system "${CMAKE_SYSTEM_NAME}")
if(_nexus_pre_system STREQUAL "")
    set(_nexus_pre_system "${CMAKE_HOST_SYSTEM_NAME}")
endif()
nexus_check_v2_top_level_target(
    SYSTEM_NAME "${_nexus_pre_system}"
    CROSSCOMPILING "${CMAKE_CROSSCOMPILING}"
    V1_LEGACY "${NEXUS_V1_LEGACY}"
    V2_CORE_ONLY "${NEXUS_V2_CORE_ONLY}"
    OUT_MODE _nexus_pre_mode
    OUT_ERROR _nexus_pre_err
)
if(_nexus_pre_mode STREQUAL "REFUSE")
    message(FATAL_ERROR "${_nexus_pre_err}")
endif()

if(NOT NEXUS_V1_LEGACY)
    if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0 CACHE STRING "Minimum macOS deployment target for Nexus v2")
    endif()
    project(nexus_v2 VERSION 2.0.0 LANGUAGES C CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
    if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
        set(CMAKE_BUILD_TYPE Release CACHE STRING "Default build type" FORCE)
    endif()
    if(APPLE)
        enable_language(OBJCXX)
    endif()

    option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check (the nightly)" OFF)
    enable_testing()

    # Tier 1: Kernel (core/ L1-L9, <= 12,000 LOC)
    add_subdirectory(core)

    # Re-check after project() resolves any toolchain file's CMAKE_SYSTEM_NAME / CMAKE_CROSSCOMPILING.
    nexus_check_v2_top_level_target(
        SYSTEM_NAME "${CMAKE_SYSTEM_NAME}"
        CROSSCOMPILING "${CMAKE_CROSSCOMPILING}"
        V1_LEGACY "${NEXUS_V1_LEGACY}"
        V2_CORE_ONLY "${NEXUS_V2_CORE_ONLY}"
        OUT_MODE _nexus_v2_mode
        OUT_ERROR _nexus_v2_err
    )
    if(_nexus_v2_mode STREQUAL "REFUSE")
        message(FATAL_ERROR "${_nexus_v2_err}")
    endif()

    add_test(NAME v2_top_level_target_guard
        COMMAND "${CMAKE_COMMAND}" "-DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/v2_target_guard_test.cmake")

    add_test(NAME v2_vendor_provenance_check
        COMMAND "${CMAKE_COMMAND}" "-DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/vendor_provenance_test.cmake")
    set_tests_properties(v2_vendor_provenance_check PROPERTIES LABELS check)

    # vendor/crates holds exactly the locked crates, with licences that allow it (cmake/cargo_vendor.cmake).
    add_test(NAME cargo_vendor_manifest_test
        COMMAND "${CMAKE_COMMAND}" "-DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/cargo_vendor_manifest_test.cmake")
    set_tests_properties(cargo_vendor_manifest_test PROPERTIES LABELS check)

    # Tier 2 & Tier 3: Engine (app/ A1-A13 + nexus-engine + application.{dylib,so} + Nexus.app)
    # and Scripts (scripts/ S1-S9) on macOS client + macOS/Linux server cutover targets.
    if(_nexus_v2_mode STREQUAL "UNIFIED")
        add_test(NAME starlark_offline_cache_test
            COMMAND "${CMAKE_COMMAND}"
                    "-DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
                    "-DOUTER_GENERATOR=${CMAKE_GENERATOR}"
                    "-DOUTER_C_COMPILER=${CMAKE_C_COMPILER}"
                    "-DOUTER_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/tests/starlark_offline_cache_test.cmake")
        set_tests_properties(starlark_offline_cache_test PROPERTIES LABELS check)

        add_subdirectory(app)
        add_subdirectory(scripts)
        if(NEXUS_APP_TESTS)
            add_subdirectory(tests/behaviour/v1-parity/row-53)
        endif()

        # v1-parity behaviour tests (tests/behaviour/v1-parity/): red until each v1 feature is ported, so off by
        # default and out of per-commit CI. ctest -L v1-parity runs them. Two are in per-commit CI already, because
        # their features are ported and they pass: v1_parity_row_53 (added above with the app tests) and
        # behaviour_v1_parity_usage (app/CMakeLists.txt adds it with the desktop's tests); v2-unified's Linux legs run
        # every registered test not labelled nightly, these two among them (docs/ci-tiers.md, "What v2-unified runs").
        option(NEXUS_V1_PARITY_TESTS "Build the v1-parity behaviour tests (label v1-parity)" OFF)
        if(NEXUS_V1_PARITY_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/behaviour/v1-parity/CMakeLists.txt")
            add_subdirectory(tests/behaviour/v1-parity)
        endif()

        if(MSVC)
            set(v2_e2e_warnings /W4 /WX /permissive- /utf-8)
        else()
            set(v2_e2e_warnings -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
        endif()

        add_executable(v2_full_stack_e2e_test tests/v2_full_stack_e2e_test.cpp)
        target_link_libraries(v2_full_stack_e2e_test PRIVATE nexus_app_engine)
        target_compile_options(v2_full_stack_e2e_test PRIVATE ${v2_e2e_warnings})
        target_compile_definitions(v2_full_stack_e2e_test PRIVATE
            NEXUS_E2E_ENGINE_BIN="$<TARGET_FILE:nexus-engine>"
            NEXUS_E2E_APP_MODULE="$<TARGET_FILE:application>"
            NEXUS_E2E_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
        add_dependencies(v2_full_stack_e2e_test nexus-engine application)
        set_target_properties(v2_full_stack_e2e_test PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")

        add_test(NAME v2_full_stack_e2e_test COMMAND $<TARGET_FILE:v2_full_stack_e2e_test>)
        # A 180 s end-to-end run: the nightly tier (per-commit CI runs -LE '^nightly$').
        set_tests_properties(v2_full_stack_e2e_test PROPERTIES
            LABELS "e2e;functional;nightly"
            TIMEOUT 180)

        # The live cutover is refused in every ordinary build (NEXUS_ENABLE_CUTOVER, app/migration/CMakeLists.txt), so
        # the engine's own path through it ran nowhere. The same file's cutover phase alone, about a second, with the
        # cutover built in: a made-up v1 directory, a stand-in service control, a commit and a rollback. The live
        # library stands before the engine, so its handover.cpp is the one linked; the test checks that it is.
        if(NOT WIN32)
            add_executable(v2_live_cutover_test tests/v2_full_stack_e2e_test.cpp)
            target_link_libraries(v2_live_cutover_test PRIVATE nexus_app_migration_live nexus_app_engine)
            target_compile_options(v2_live_cutover_test PRIVATE ${v2_e2e_warnings})
            target_compile_definitions(v2_live_cutover_test PRIVATE
                NEXUS_E2E_LIVE_CUTOVER=1
                NEXUS_E2E_ENGINE_BIN="$<TARGET_FILE:nexus-engine>"
                NEXUS_E2E_APP_MODULE="$<TARGET_FILE:application>"
                NEXUS_E2E_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
            set_target_properties(v2_live_cutover_test PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tests")
            add_test(NAME v2_live_cutover_test COMMAND $<TARGET_FILE:v2_live_cutover_test>)
            set_tests_properties(v2_live_cutover_test PROPERTIES LABELS "e2e;functional" TIMEOUT 60)
        endif()
    else()
        message(STATUS "Nexus v2: NEXUS_V2_CORE_ONLY=ON — building core/ only (app/ and scripts/ skipped by explicit request)")
    endif()

    # The unified client owns the public Nexus.app when it is present. A core-only build
    # still installs the recovery CLI bundle under its established name.
    if(TARGET nexus_unified_client_app)
        install(TARGETS nexus_unified_client_app BUNDLE DESTINATION .)
    elseif(TARGET nexus_app)
        install(TARGETS nexus_app BUNDLE DESTINATION .)
    endif()

    if(NEXUS_APP_TESTS)
        include(cmake/plain_flush.cmake)
    endif()
    include(cmake/v2_silent_tests.cmake)
    include(cmake/no_test_timeouts.cmake)
    return()
endif()

message(STATUS "configuring the v1 tree: NEXUS_V1_LEGACY=ON")

# Prax runs on macOS 26 or newer; set before project(), which reads it.
set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0 CACHE STRING "Oldest macOS the build runs on")

# Prax compiles with clang and links with lld on Linux, not gcc (below), so on Linux a configure that names no compiler
# takes clang where clang and lld are installed, rather than the system's cc and c++, which are gcc's on most
# distributions.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" AND NOT CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
    find_program(NEXUS_CLANGXX NAMES clang++)
    find_program(NEXUS_CLANG NAMES clang)
    find_program(NEXUS_LLD NAMES ld.lld)
    if(NEXUS_CLANGXX AND NEXUS_CLANG AND NEXUS_LLD AND NOT CMAKE_C_COMPILER AND NOT DEFINED ENV{CC})
        set(CMAKE_C_COMPILER "${NEXUS_CLANG}")
        set(CMAKE_CXX_COMPILER "${NEXUS_CLANGXX}")
    endif()
endif()

project(nexus VERSION 1.0.80 LANGUAGES C CXX)
# Apple Watch builds the watch app alone, without Prax or the desktop's parts (cmake/watchos.cmake, docs/watch.md).
if(CMAKE_SYSTEM_NAME STREQUAL "watchOS")
    include(cmake/watchos.cmake)
    return()
endif()
# What each test runs, recorded from here on, so the pull request tier builds its own targets alone (tier_pr_build,
# cmake/tiers.cmake). Before the first add_test.
include(cmake/test_targets.cmake)
# Where a test's short directory holding a Unix socket lives (NEXUS_SOCKET_TEMP): /tmp, or a CI runner's own TMPDIR.
include(cmake/socket_temp.cmake)
# The app's platform layer (src/platform_mac.mm) is Objective-C++.
if(APPLE)
    enable_language(OBJCXX)
endif()
# The identity Nexus.app, the one program, is signed with, so a macOS privacy grant lasts across builds.
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    include(cmake/macos_signing.cmake)
endif()
# Windows is 64-bit only: there is no 32-bit build.
if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "nexus: Windows builds are 64-bit only; configure with -A x64")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# nexus has no C++ modules, so its sources are not scanned for them. CMake 3.28 scans C++20 sources by default with
# Ninja, which needs clang-scan-deps: on Ubuntu that is in clang-tools, not in clang, and a build with the packages of
# docs/setup.md stopped at its first file ("CMAKE_CXX_COMPILER_CLANG_SCAN_DEPS-NOTFOUND: not found").
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_LINK_LIBRARIES_STRATEGY REORDER_FREELY)

# Prax builds with clang (and MSVC on Windows), not gcc: its headers use clang's builtins (pr/type_traits.h,
# __is_trivially_destructible), so gcc fails in Prax's first file. A gcc configure still builds the targets without
# Prax (the sandbox's programs, nexus_sandbox_tools, as CI's claude-driver-wall-linux does on GitHub's runners), so
# this says so once rather than refusing.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    message(WARNING "nexus: Prax, which nexus builds on, compiles with clang, not gcc: with gcc only the targets "
        "without Prax build (nexus_sandbox_tools). Configure with CC=clang CXX=clang++ (on Ubuntu: apt install clang "
        "lld) for nexus.")
endif()

# Clang on Linux links with lld unless the configure names a linker: Prax builds Release with LTO
# (CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE in its CMakeLists.txt), so its static libraries hold LLVM bitcode, which
# GNU ld cannot read ("file format not recognized").
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND NOT CMAKE_LINKER_TYPE)
    find_program(NEXUS_LLD NAMES ld.lld)
    if(NEXUS_LLD)
        set(CMAKE_LINKER_TYPE LLD)
        # CMAKE_LINKER_TYPE is CMake 3.29's; 3.28 (Ubuntu 24.04's cmake) ignores it and links with GNU ld.
        if(CMAKE_VERSION VERSION_LESS 3.29)
            add_link_options(-fuse-ld=lld)
        endif()
    else()
        message(WARNING "nexus: clang on Linux links Prax's LTO libraries with lld, which was not found: only the "
            "targets without Prax link (nexus_sandbox_tools). Install it (on Ubuntu: apt install lld) for nexus.")
    endif()
endif()

# Prax options: leave out what this window does not use. PR_JS is set in cmake/prax.cmake for the fork pin only
# (it no longer exists upstream).
set(PR_CHARSET_LEGACY OFF CACHE BOOL "" FORCE)

# Prax's Linux desktop backends (lib/app's X11 and Wayland, lib/font's fontconfig; on by default in Prax on Linux) link
# the system's xcb, xkbcommon, Wayland, libdecor and fontconfig, which its configure requires through pkg-config. Only
# the window uses them, so Wayland and fontconfig follow NEXUS_WINDOW (off by default on Linux, below): a configure
# without the window (a server, CI's Linux jobs, WSL2) leaves them out and needs none of those packages. The X11 backend
# is never built: nexus on Linux is Wayland only (AGENTS.md, "Platform targets"). NEXUS_WINDOW is read here before its
# option is declared: not yet set means its Linux default, off. Set on every configure, so that turning the window on
# or off in a build tree that exists turns them with it.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(NEXUS_WINDOW)
        set(nexus_linux_desktop ON)
    else()
        set(nexus_linux_desktop OFF)
    endif()
    set(PR_APP_X11 OFF CACHE BOOL "lib/app's X11 backend (never: nexus on Linux is Wayland only)" FORCE)
    set(PR_APP_WAYLAND ${nexus_linux_desktop} CACHE BOOL "lib/app's Wayland backend (follows NEXUS_WINDOW)" FORCE)
    set(PR_FONT_FONTCONFIG ${nexus_linux_desktop} CACHE BOOL "lib/font's fontconfig backend (follows NEXUS_WINDOW)" FORCE)
endif()

# Prax's TLS on Android is its OpenSSL backend, which needs OpenSSL's libssl as well as libcrypto, found installed at
# configure. The Android build compiles OpenSSL itself, as iOS does (cmake/ios_link.cmake), so Prax's TLS, which only
# the sprint tab's page uses, is off until that page is built for Android (cmake/android.cmake).
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    set(PR_TLS_OPENSSL OFF CACHE BOOL "lib/tls's OpenSSL backend (off on Android: cmake/android.cmake)" FORCE)
endif()

include(FetchContent)
# Prax, at one of two pins (NEXUS_PRAX_PIN): cmake/prax.cmake says which and why.
include(cmake/prax.cmake)

# NEXUS_OWN_OPTIMIZATION: an optimisation flag (say -O0) for nexus's own code alone in a Release build, in place of the
# one CMAKE_<LANG>_FLAGS_RELEASE gives; empty (the default) changes nothing. ci.yml's linux job (nexus-build linux-pr)
# and its linux-window jobs (nexus-build linux-window) give -O0: a pull request that edits a widely included header
# recompiles about 90 of nexus's translation units, half the CPU time at -O0 (230 s to 114 s for PR #885's, on
# hetzner1), while Prax, configured above with the flags as they were, keeps -O3: a pull request rarely recompiles it,
# and its code runs as fast as in Release. A directory's targets take its flags as they stand at its end, so this
# changes the flags of this directory and those added below it, and not Prax's. NDEBUG stays as Release has it.
set(NEXUS_OWN_OPTIMIZATION "" CACHE STRING "An optimisation flag for nexus's own code in a Release build (empty: the default)")
if(NEXUS_OWN_OPTIMIZATION)
    if(NOT NEXUS_OWN_OPTIMIZATION MATCHES "^-O[0-3sz]$")
        message(FATAL_ERROR "NEXUS_OWN_OPTIMIZATION is '${NEXUS_OWN_OPTIMIZATION}', not an optimisation flag such as -O0")
    endif()
    # The flag Release gave, for the hot code below.
    string(REGEX MATCH "-O[0-3sz]" nexus_release_optimization "${CMAKE_CXX_FLAGS_RELEASE}")
    foreach(lang C CXX)
        string(REGEX REPLACE "(^| )-O[0-3sz]( |$)" "\\1${NEXUS_OWN_OPTIMIZATION}\\2" CMAKE_${lang}_FLAGS_RELEASE "${CMAKE_${lang}_FLAGS_RELEASE}")
        if(NOT CMAKE_${lang}_FLAGS_RELEASE MATCHES "(^| )${NEXUS_OWN_OPTIMIZATION}( |$)")
            message(FATAL_ERROR "NEXUS_OWN_OPTIMIZATION: CMAKE_${lang}_FLAGS_RELEASE ('${CMAKE_${lang}_FLAGS_RELEASE}') names no -O flag to replace")
        endif()
    endforeach()
    # Hot code keeps Release's flag (the source's own option comes after the configuration's flags, so it wins): the
    # SHA-256 that hashes builds of nexus (installs, swaps, the supervisor) is 6 times slower at -O0 (64 MiB in 171 ms
    # at -O3, 1053 ms at -O0, hetzner1), and the link's install tests took twice as long with it at -O0.
    set_source_files_properties(src/server/sha256.cpp PROPERTIES COMPILE_OPTIONS "${nexus_release_optimization}")
elseif(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT MSVC)
    # The same in a Debug build (ci.yml's macOS jobs, mac-debug at -O0): the SHA-256 at -O2, asserts kept. At -O0 it
    # read 71 MB (Nexus.app) at about 50 MB/s on mini-m5, and every install a test makes reads the build whole several
    # times: link_e2e_install_swap spent 11 of its 20 s staging and placing two builds (2026-12-04).
    set_source_files_properties(src/server/sha256.cpp PROPERTIES COMPILE_OPTIONS "-O2")
endif()

# Whole-program optimisation in Release (NEXUS_LTO). Prax turns it on for its own libraries
# (CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE in its CMakeLists.txt): MSVC's /GL and /LTCG, LLVM bitcode with clang. It is
# a shipping optimisation: the nightly and shipped builds keep it, and the per-pull-request builds turn it off
# (.github/actions/windows-build and nexus-build, `lto`), where the whole-program link of each window program took most
# of the Windows job's 2 minutes (about 53 s for one, run 45856240787). Prax is never patched, so with it off nexus clears
# the property on every Prax target after Prax is added. tests/build/lto_check.cmake (build_unit_lto) holds the record
# written here to the option.
option(NEXUS_LTO "Whole-program optimisation in Release, in Prax's libraries as Prax sets it" ON)
function(nexus_prax_targets dir out)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(sub IN LISTS subdirs)
        nexus_prax_targets("${sub}" more)
        list(APPEND targets ${more})
    endforeach()
    set(${out} "${targets}" PARENT_SCOPE)
endfunction()
nexus_prax_targets("${prax_SOURCE_DIR}" nexus_prax_all_targets)
set(nexus_prax_ipo_record "NEXUS_LTO=${NEXUS_LTO}\n")
foreach(target IN LISTS nexus_prax_all_targets)
    get_target_property(type ${target} TYPE)
    if(NOT type MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
        continue()
    endif()
    if(NOT NEXUS_LTO)
        set_target_properties(${target} PROPERTIES INTERPROCEDURAL_OPTIMIZATION_RELEASE OFF
            INTERPROCEDURAL_OPTIMIZATION OFF)
    endif()
    get_target_property(ipo ${target} INTERPROCEDURAL_OPTIMIZATION_RELEASE)
    string(APPEND nexus_prax_ipo_record "${target} ${ipo}\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/prax-ipo.txt" "${nexus_prax_ipo_record}")

# iOS and iPadOS build the client alone (cmake/ios.cmake), and set the options' defaults below for it.
set(NEXUS_IOS OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    include(cmake/ios.cmake)
endif()
# Android builds the client alone (cmake/android.cmake), in the same way.
set(NEXUS_ANDROID OFF)
if(CMAKE_SYSTEM_NAME STREQUAL "Android")
    include(cmake/android.cmake)
endif()

# A static library of ours compiles without waiting for the static libraries it links, which only its users' links
# need: so nexus_sync, and every library over it, compiles beside schema's generated code (nexus_wire) rather than after
# it, and CI's 2-minute build is not one long chain. Set after Prax, so Prax's own targets keep their order.
set(CMAKE_OPTIMIZE_DEPENDENCIES ON)

if(MSVC)
    set(NEXUS_WARNINGS /W4 /WX)
    # Sources and strings are UTF-8, as with every other compiler. Without /utf-8 MSVC writes a \u escape in a narrow
    # string in the ANSI code page: the phone title's ellipsis (\u2026) was the single byte 0x85, not UTF-8. Prax sets
    # it for its own directory only. src/view.cpp asserts it.
    add_compile_options(/utf-8)
    # getenv, strerror and the like are standard C, which MSVC's CRT deprecates in favour of its own; Prax does the same.
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
else()
    set(NEXUS_WARNINGS -Wall -Wextra -Wpedantic -Werror)
    # A designated initializer that names some of a struct's fields is how Prax's descriptors are written, by design:
    # the fields left out take their zero defaults, and the window's code has hundreds of them. LLVM's clang 18 began
    # to report each one under -Wextra's -Wmissing-field-initializers, and clang 19 gave the report a name of its own,
    # -Wmissing-designated-field-initializers, so that it can be turned off alone. Apple's clang does not report it,
    # so macOS, where every pull request builds, still holds positional initializers to the full warning. clang 18
    # has no way to turn off the designated case alone.
    if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        if(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 19)
            list(APPEND NEXUS_WARNINGS -Wno-missing-designated-field-initializers)
        elseif(CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 18)
            list(APPEND NEXUS_WARNINGS -Wno-missing-field-initializers)
        endif()
    endif()
endif()

# The window: the app and the libraries and tests that draw or set text (the view, the terminal tabs, the sprint tab).
# On by default on macOS and Windows. On Windows the app builds against Prax's Win32 backend, and its link is
# nexus-link-relay inside WSL2 (src/relay/relay_wire.h). On Linux it is off by default, since most Linux machines that
# build nexus are servers, and on (-DNEXUS_WINDOW=ON) for a desktop: a Wayland client over Prax's Wayland backend and
# fontconfig, which need the system's Wayland, xkbcommon, libdecor and fontconfig packages (docs/setup.md). Off,
# everything else still builds and tests: the model, the link's states, the store, the driver protocol and supervisor,
# nexus-server, and the window's logic.
if(APPLE OR WIN32)
    set(nexus_window_default ON)
else()
    set(nexus_window_default OFF)
endif()
option(NEXUS_WINDOW "Build the window (the app, its view, terminals and sprint tab, and their tests)"
    ${nexus_window_default})
# The window's logic (src/command.h runCommand, and what uses it: the remote and sprint logic, the link, nexus-server and
# their tests) starts processes through Prax's lib/process. On by default on macOS and Linux (and so inside WSL2), where
# lib/process's POSIX backend runs (on Linux over the workaround above, "Prax's lib/process on Linux"), and on Windows,
# where it runs over its Win32 backend and the window needs it.
option(NEXUS_WINDOW_LOGIC "Build the window's logic over Prax's lib/process, and what uses it (the link included)" ON)
if(NEXUS_WINDOW AND NOT NEXUS_WINDOW_LOGIC)
    message(FATAL_ERROR "nexus: the window needs its logic; configure with -DNEXUS_WINDOW_LOGIC=ON or -DNEXUS_WINDOW=OFF")
endif()

# The link between the window and nexus-server: mosh's transport (cmake/mosh.cmake). OFF builds
# without nexus-server and without the window's --server; the model checks need neither. It uses the window's logic, so
# it is on by default where that is.
# On Windows only the window (the UI overlay) is native: nexus-server and the mosh link run as the Linux build inside
# WSL2: the native window starts the window's link there, nexus-link-relay, and talks to it over its standard input and
# output (src/relay/relay_wire.h says why). So none of them is built natively on Windows: the link
# is off there and cannot be turned on, and nexus-server's POSIX parts (the real filesystem under the store, the
# drivers' poll loop, the fake driver and their functional tests) are left out below.
if(WIN32)
    set(nexus_link_default OFF)
else()
    set(nexus_link_default ${NEXUS_WINDOW_LOGIC})
endif()
option(NEXUS_LINK "Build nexus-server and the window's --server over mosh's transport"
    ${nexus_link_default})
# The client lock's stand-in authenticator (src/lock_test_authenticator.cpp), for running the window where no one can
# authenticate. A build with it unlocks with no real check: never on, never shipped (docs/security.md).
option(NEXUS_TEST_AUTHENTICATOR "Build the app with the lock's stand-in authenticator (testing only, never shipped)" OFF)
# The Windows window's NEXUS_WSL_RELAY hook (src/main.cpp): the relay's command in WSL2 taken from the environment, for
# a test's own relay. A build with it runs whatever that variable names: never on, never shipped.
option(NEXUS_TEST_WSL_RELAY "Build the Windows window with the NEXUS_WSL_RELAY test hook (testing only, never shipped)" OFF)
if(WIN32)
    if(NEXUS_LINK)
        message(FATAL_ERROR "nexus: on Windows nexus-server and the mosh link run as the Linux build inside WSL2, and "
            "only the window is built natively; configure with -DNEXUS_LINK=OFF (build the link and nexus-server inside "
            "WSL2 instead)")
    endif()
    message(STATUS "nexus: Windows builds the window only; nexus-server, the mosh link and the store's POSIX "
        "filesystem run as the Linux build inside WSL2, and are not built here")
endif()
# nexus-server's own parts (the store, the server's tabs on it, the driver protocol and the driver supervisor) and
# their tests are built where nexus-server runs: macOS and Linux, and so inside WSL2 on Windows. A native Windows build
# leaves them out, and keeps every library the window links (the model, the link's states with the accounts, the
# settings files, the hitch detector, the board's scroller, the terminal tab's launch line), the formats' tables the
# window and the server will share (nexus_wire, docs/formats.md), their unit tests and the WSL2 terminal test
# (tests/window wsl2_terminal). The model checks' walks are left out there too: TLC runs them on
# Linux and macOS (tests/model tlc_test).
if(WIN32 OR NEXUS_IOS OR NEXUS_ANDROID)
    set(NEXUS_SERVER_PARTS OFF)
else()
    set(NEXUS_SERVER_PARTS ON)
endif()
if(NEXUS_LINK AND NOT NEXUS_WINDOW_LOGIC)
    message(FATAL_ERROR "nexus: the link (nexus-server and the window's --server) uses the window's logic, which is off "
        "(NEXUS_WINDOW_LOGIC). Configure with -DNEXUS_LINK=OFF, or with -DNEXUS_WINDOW_LOGIC=ON.")
endif()
if(NEXUS_LINK)
    include(cmake/mosh.cmake)
endif()

# nexus's built-in Tailscale (docs/tailscale.md): the Go shim over tsnet (src/tailscale), built with the pinned Go
# toolchain, and its tests. Layer 0 builds it and nothing links it yet, so it is off by default and needs Go when on;
# src/tailscale/CMakeLists.txt builds it on its own, without Prax, as CI does.
option(NEXUS_TAILSCALE "Build the Tailscale shim (src/tailscale) and its tests (needs Go)" OFF)
if(NEXUS_TAILSCALE)
    include(cmake/tailscale.cmake)
endif()

# What Claude's sandbox needs on Linux and WSL2, bubblewrap and socat, built from pinned sources so no machine installs
# them (cmake/sandbox.cmake); nexus-server, whose drivers use them, depends on them. macOS's sandbox is the system's.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(nexus_sandbox_default ${NEXUS_LINK})
else()
    set(nexus_sandbox_default OFF)
endif()
option(NEXUS_SANDBOX_TOOLS "Build bubblewrap and socat for the Claude driver's sandbox (Linux only)"
    ${nexus_sandbox_default})
if(NEXUS_SANDBOX_TOOLS)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
        message(FATAL_ERROR "nexus: bubblewrap and socat are the sandbox's on Linux only; configure with "
            "-DNEXUS_SANDBOX_TOOLS=OFF")
    endif()
    include(cmake/sandbox.cmake)
endif()

include(cmake/policy.cmake)

# The non-drawing logic: tabs, transcripts, drafts, send and queue, and when the overlay shows and hides (overlay.h).
# No OS, no time.
add_library(nexus_model STATIC src/model.cpp src/overlay.cpp src/toggle_motion.cpp src/cursor.cpp src/credits_bubble.cpp src/client_lock.cpp src/attachments.cpp
    src/prompt_quotes.cpp src/client_reload_attempts.cpp src/notice_tray.cpp)
# The words it puts on screen (the lock's, the credits bubble's) default to the shipped profile (cmake/ui_defaults.cmake).
include(cmake/ui_defaults.cmake)
target_include_directories(nexus_model PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(nexus_model PRIVATE ${NEXUS_WARNINGS})

# Voice (src/voice): which AI a spoken prompt is for (name_match.h) and one voice turn of a client (voice_turn.h).
# Pure C++, with no Prax, no OS and no time, so that the iPhone's window and a native watch client share it
# (docs/voice.md). The OS's speech recognition and synthesis are the host's, behind src/voice/speech.h.
add_library(nexus_voice STATIC src/voice/name_match.cpp src/voice/voice_turn.cpp src/voice/voice_host.cpp)
target_include_directories(nexus_voice PUBLIC src)
target_compile_options(nexus_voice PRIVATE ${NEXUS_WARNINGS})

# The accounts and AIs nexus-server holds (src/accounts/registry.h): their rules, their JSON files' text (with
# Prax's JSON), and the accounts the server picks. No OS, no time.
add_library(nexus_accounts STATIC src/accounts/registry.cpp)
target_include_directories(nexus_accounts PUBLIC src)
target_compile_options(nexus_accounts PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_accounts PUBLIC prax::json prax::core nexus_policy)

# The two states mosh's transport keeps in step between the window and nexus-server (the person's actions up, the tabs
# down), what the server does with an action, and what the window shows of the tabs. No OS, no time.
# From state format 4 the bytes are schema's tables (nexus_wire, cmake/schema.cmake); before it the hand-written codecs.
add_library(nexus_sync STATIC src/sync/formats.cpp src/sync/actions.cpp src/sync/sessions.cpp
    src/sync/pacer.cpp
    src/sync/tables_codec.cpp src/sync/tables_actions.cpp
    src/sync/hub.cpp src/sync/friend_notes.cpp src/sync/mirror.cpp src/sync/tab_sessions.cpp src/sync/client.cpp src/sync/ai_strip.cpp src/sync/secrets.cpp src/sync/notes.cpp
    src/sync/signin.cpp src/sync/redial.cpp src/sync/disconnected.cpp src/sync/dashboards.cpp src/sync/attention.cpp
    src/sync/problem_lines.cpp src/sync/sign_in_notices.cpp src/sync/bus_envelope.cpp
    src/sync/ledger.cpp src/sync/terminal_state.cpp src/sync/merge.cpp src/sync/hub_merge.cpp src/sync/ui_bundle.cpp)
target_include_directories(nexus_sync PUBLIC src)
target_compile_definitions(nexus_sync PRIVATE NEXUS_VERSION="${PROJECT_VERSION}")
target_compile_options(nexus_sync PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_sync PUBLIC nexus_model nexus_accounts nexus_wire nexus_policy)

if(NEXUS_SERVER_PARTS)
    # nexus-server's durable state: the tabs and each client's applied counter over a crash-safe journal, behind a
    # filesystem seam (src/store/fs.h) so that its tests run in memory. No Prax, no OS beyond the files. The real
    # filesystem (make_posix_fs) is POSIX, as nexus-server is.
    add_library(nexus_store STATIC src/store/codec.cpp src/store/journal.cpp src/store/mem_fs.cpp src/store/store.cpp
        src/store/posix_fs.cpp)
    target_include_directories(nexus_store PUBLIC src)
    target_compile_options(nexus_store PRIVATE ${NEXUS_WARNINGS})

    # nexus-server's tabs on the store: the Hub's TabStore over src/store (no mosh, so its tests build without the
    # link), the secret dialog's account files over the same filesystem seam (src/server/secret_files.h), and where its
    # answers and log lines go (src/server/secret_lines.h, which writes the driver protocol's `secret` line).
    add_library(nexus_durable STATIC src/server/durable.cpp src/server/secret_files.cpp src/server/secret_lines.cpp
                src/server/login_life.cpp)
    target_include_directories(nexus_durable PUBLIC src)
    target_compile_options(nexus_durable PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_durable PUBLIC nexus_sync nexus_store nexus_driver)

    # The driver protocol (docs/driver-protocol.md): the lines nexus-server and an AI's driver process exchange,
    # their encoding and decoding, and a reader that cuts a stream into them. No OS, no time, no processes.
    add_library(nexus_driver STATIC src/driver/protocol.cpp)
    target_include_directories(nexus_driver PUBLIC src)
    target_compile_options(nexus_driver PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_driver PUBLIC prax::json prax::core)

    # The driver supervisor (src/server/supervisor.h): what nexus-server does with one session's driver, as a pure
    # state machine; the drivers file (src/server/driver_table.h); and the server's home and config
    # (src/server/home.h). No OS, no time, no processes.
    add_library(nexus_supervisor STATIC src/server/supervisor.cpp src/server/driver_table.cpp src/server/home.cpp
        src/server/driver_messages.cpp src/server/swap_record.cpp src/server/driver_jobs.cpp)
    target_include_directories(nexus_supervisor PUBLIC src)
    target_compile_options(nexus_supervisor PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_supervisor PUBLIC nexus_sync nexus_driver nexus_config)

    # The AIs' driver processes in nexus-server's poll loop (src/server/drivers.h), over the supervisor. POSIX
    # (poll, process ids), like the rest of nexus-server.
    # With the reading of the images a reply names (src/server/reply_image.h), from where its session's AI reads.
    add_library(nexus_drivers STATIC src/server/drivers.cpp src/server/reply_image.cpp src/server/bus_relay.cpp
        src/server/note_store.cpp)
    target_include_directories(nexus_drivers PUBLIC src)
    target_compile_options(nexus_drivers PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_drivers PUBLIC nexus_supervisor nexus_reply_images nexus_one_home nexus_ai_health)

    # One home (src/server/one_home.h, docs/one-home.md): each AI's home, its old homes and the plan that makes a home.
    # Reads the file system; the command that makes one is nexus_server's (one_home_command.cpp).
    add_library(nexus_one_home STATIC src/server/one_home.cpp)
    target_include_directories(nexus_one_home PUBLIC src)
    target_compile_options(nexus_one_home PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_one_home PUBLIC nexus_supervisor nexus_accounts)

    # The AI health check (src/server/ai_health.h): whether each AI can run, before any prompt, and the book of its
    # verdicts (src/server/ai_readiness.h, models/AIReadiness.tla). Its files and processes go through seams, so its
    # unit tests use neither.
    add_library(nexus_ai_health STATIC src/server/ai_readiness.cpp src/server/ai_health.cpp)
    target_include_directories(nexus_ai_health PUBLIC src)
    target_compile_options(nexus_ai_health PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ai_health PUBLIC nexus_supervisor nexus_durable nexus_one_home)
    if(APPLE)
        # macOS privacy's preflight (ai_health.cpp RealFiles::privacy) takes CoreFoundation strings.
        target_link_libraries(nexus_ai_health PRIVATE "-framework CoreFoundation")
    endif()

    # nexus_github in the server (src/server/github_call.h): the server policy's decision of a gh call
    # (policy/rules/server/github.star) and the command that runs it with GH_TOKEN from nova-secrets. No OS, no time.
    add_library(nexus_github_call STATIC src/server/github_call.cpp)
    target_include_directories(nexus_github_call PUBLIC src)
    target_compile_options(nexus_github_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_github_call PUBLIC nexus_policy PRIVATE prax::json)

    # nexus keeps house (src/server/housekeeping.h, docs/housekeeping.md, models/Housekeeping.tla): what can be made
    # again, removed on a timer and when a disk runs low. The rules and the run behind an Fs seam (pure, no clock), and
    # the real Fs, the run's process and the policy's settings (POSIX).
    add_library(nexus_housekeeping STATIC src/server/housekeeping.cpp src/server/housekeeping_posix.cpp
        src/server/housekeeping_policy.cpp)
    target_include_directories(nexus_housekeeping PUBLIC src)
    target_compile_options(nexus_housekeeping PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_housekeeping PUBLIC prax::json prax::core)

    # Keeping each harness up to date (src/server/harness_update.h, models/HarnessUpdate.tla): the book and the steps,
    # over ports, so their unit tests run no program and touch no file; the real ports are nexus_harness_update_posix.
    add_library(nexus_harness_update STATIC src/server/harness_update.cpp)
    target_include_directories(nexus_harness_update PUBLIC src)
    target_compile_options(nexus_harness_update PRIVATE ${NEXUS_WARNINGS})

    # The server's terminals (docs/terminals.md): what each terminal action does (src/server/terminal_book.h, pure, the
    # code models/ServerTerminals.tla's trace check drives), the screens' rows and input modes over Prax's lib/vterm
    # (src/server/terminal_screen.h), and the shells on pseudoterminals in the server's poll loop
    # (src/server/terminal_host.h).
    add_library(nexus_terminal_book STATIC src/server/terminal_book.cpp)
    target_include_directories(nexus_terminal_book PUBLIC src)
    target_compile_options(nexus_terminal_book PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminal_book PUBLIC nexus_sync)
    add_library(nexus_terminal_host STATIC src/server/terminal_screen.cpp src/server/terminal_host.cpp)
    target_include_directories(nexus_terminal_host PUBLIC src)
    target_compile_options(nexus_terminal_host PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminal_host PUBLIC nexus_terminal_book prax::vterm)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(nexus_terminal_host PRIVATE util)     # forkpty
    endif()

    add_library(nexus_services STATIC src/server/service_process.cpp src/server/service_manifest.cpp)
    target_include_directories(nexus_services PUBLIC src)
    target_compile_options(nexus_services PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_services PUBLIC nexus_supervisor PRIVATE nexus_accounts prax::json)

    # The credential choice's server side (src/server/credentials.h): the owner-only read of credentials.json, its
    # strict JSON, and the check of the server policy's decision (policy/rules/server/credentials.star).
    add_library(nexus_credentials STATIC src/server/credentials.cpp)
    target_include_directories(nexus_credentials PUBLIC src)
    target_compile_options(nexus_credentials PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_credentials PUBLIC nexus_policy PRIVATE prax::json)

    # Server-brokered minimal Mox email tool (src/server/mail_call.h, roadmap t-v1-mail-min): runs IMAP/SMTP
    # commands off-loop with only the calling AI's own MOX_* secret injected via nova-secrets seat nexus-server.
    add_library(nexus_mail_call STATIC src/server/mail_call.cpp)
    target_include_directories(nexus_mail_call PUBLIC src)
    target_compile_options(nexus_mail_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_mail_call PUBLIC nexus_credentials nexus_driver PRIVATE prax::json)

    # In-app sign-in's processes (src/server/signin_runner.h): `claude setup-token` under a pty, the helper's socket,
    # the callback's replay on loopback; and the helper itself, nexus-signin-open, which stands in for a browser: a mode
    # of the one program (src/launch_mode.h), linked into it below.
    add_library(nexus_signin_runner STATIC src/server/signin_runner.cpp)
    target_include_directories(nexus_signin_runner PUBLIC src)
    target_compile_options(nexus_signin_runner PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_signin_runner PUBLIC nexus_sync PRIVATE nexus_durable)
    configure_file(src/server/nexus-claude-auth ${CMAKE_CURRENT_BINARY_DIR}/nexus-claude-auth COPYONLY)
    # The server runs only this build's helper: a placed build whose bin/nexus-claude-auth differs (one copied from
    # another build) is refused, never run (Server::helperOfThisBuild).
    file(SHA256 ${CMAKE_CURRENT_SOURCE_DIR}/src/server/nexus-claude-auth NEXUS_CLAUDE_AUTH_SHA256)
    add_custom_target(nexus-claude-auth)
    add_library(nexus_signin_open STATIC src/server/signin_open.cpp)
    target_include_directories(nexus_signin_open PUBLIC src)
    target_compile_options(nexus_signin_open PRIVATE ${NEXUS_WARNINGS})

    # The Mock provider (docs/mock.md, "The Mock provider"): its driver, the scripted driver the server's
    # tests start too (src/driver/scripted.h, tests/driver nexus-fake-driver), and its sign-in helper
    # (src/server/mock_signin.h). Verbs of the one program: `nexus server mock-driver`, `nexus server mock-signin`.
    add_library(nexus_mock_provider STATIC src/driver/scripted.cpp src/server/mock_signin.cpp)
    target_include_directories(nexus_mock_provider PUBLIC src)
    target_compile_options(nexus_mock_provider PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_mock_provider PUBLIC nexus_driver nexus_sync nexus_accounts)

    # The accounts and AIs' config repository (src/server/config_repo.h): the files, and git as a child process.
    add_library(nexus_config_repo STATIC src/server/config_repo.cpp)
    target_include_directories(nexus_config_repo PUBLIC src)
    target_compile_options(nexus_config_repo PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_config_repo PUBLIC nexus_sync)

    # Placement (src/server/builds.h, docs/builds.md): the installed builds, each immutable and named by its content's
    # hash, and the one pointer to the current and previous. POSIX files and locks; no time but what is passed in.
    # The words of the lock's stand-in authenticator (cmake/stand_in_markers.cmake), which place refuses in a program.
    include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/stand_in_markers.cmake)
    set(NEXUS_STAND_IN_HALVES "")
    foreach(word IN LISTS NEXUS_STAND_IN_MARKERS)
        string(LENGTH "${word}" word_len)
        math(EXPR word_half "${word_len} / 2")
        math(EXPR word_rest "${word_len} - ${word_half}")
        string(SUBSTRING "${word}" 0 ${word_half} word_a)
        string(SUBSTRING "${word}" ${word_half} ${word_rest} word_b)
        string(APPEND NEXUS_STAND_IN_HALVES "        {\"${word_a}\", \"${word_b}\"},\n")
    endforeach()
    configure_file(src/server/stand_in_markers.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/server/stand_in_markers.h @ONLY)
    add_library(nexus_builds STATIC src/server/sha256.cpp src/server/build_manifest.cpp src/server/builds.cpp)
    target_include_directories(nexus_builds PUBLIC src PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/generated)
    target_compile_options(nexus_builds PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_builds PUBLIC nexus_store)
    target_link_libraries(nexus_supervisor PRIVATE nexus_builds)

    # The house (src/server/house.h, docs/house.md): the rough edges the AIs report and the rounds of the three
    # questions, in plain files under the server's directory, and the source a placed build holds. No time but what is
    # passed in; its writes go through a seam (house::Disk).
    add_library(nexus_house STATIC src/server/house.cpp)
    target_include_directories(nexus_house PUBLIC src)
    target_compile_options(nexus_house PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_house PUBLIC nexus_builds)
    # nexus_ui (src/server/ui_call.h): an AI's call on the person's customization layer, answered by the server on the
    # layer of the window on its machine. Pure: the layer is handed in.
    add_library(nexus_ui_call STATIC src/server/ui_call.cpp)
    target_include_directories(nexus_ui_call PUBLIC src)
    target_compile_options(nexus_ui_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ui_call PUBLIC nexus_driver prax::json)
    # The server's client UI bundle (src/server/ui_bundle_source.h): the bundle applied on its machine, else the packaged
    # client rules, read again when the file changes. Its files only; the packaged rules are handed in.
    add_library(nexus_ui_bundle_source STATIC src/server/ui_bundle_source.cpp)
    target_include_directories(nexus_ui_bundle_source PUBLIC src)
    target_compile_options(nexus_ui_bundle_source PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ui_bundle_source PUBLIC nexus_sync)
    # nexus_discord (src/server/discord_call.h): server-brokered Discord Bot REST v10 calls per AI.
    add_library(nexus_discord_call STATIC src/server/discord_call.cpp)
    target_include_directories(nexus_discord_call PUBLIC src)
    target_compile_options(nexus_discord_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_discord_call PUBLIC nexus_credentials nexus_driver PRIVATE prax::json)

    # nexus_bsky (src/server/bsky_call.h): minimal server-brokered Bluesky tool (roadmap t-v1-bsky-min). Resolves the
    # calling AI's own credential via credentials.star and runs AT Protocol calls via nova-secrets exec off-loop.
    add_library(nexus_bsky_call STATIC src/server/bsky_call.cpp)
    target_include_directories(nexus_bsky_call PUBLIC src)
    target_compile_options(nexus_bsky_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_bsky_call PUBLIC nexus_credentials nexus_driver PRIVATE prax::json)

    # Handover (src/server/handover.h, src/server/drain.h, docs/builds.md): durable, resumable handover state machine
    # under an OS lock, draining the old server and rolling back to previous when a target build fails to serve.
    add_library(nexus_handover STATIC src/server/drain.cpp src/server/supervise_state.cpp src/server/handover.cpp
                src/server/launch_agent.cpp src/server/swap.cpp)
    target_include_directories(nexus_handover PUBLIC src)
    target_compile_options(nexus_handover PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_handover PUBLIC nexus_builds nexus_store nexus_supervisor PRIVATE prax::json nexus_launch_mode)

    # Supervision (src/server/supervision.h, docs/builds.md): keeps the current placed build serving across boots,
    # drain handovers (exit 75), intentional stops (exit 0), and post-start crashes, and generates OS unit files.
    add_library(nexus_supervision STATIC src/server/supervision.cpp src/server/log_stamp.cpp)
    target_include_directories(nexus_supervision PUBLIC src)
    target_compile_options(nexus_supervision PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_supervision PUBLIC nexus_handover nexus_builds nexus_store)

    # Install (src/server/install.h, docs/builds.md "Install"): a tested build put in place of the running server through
    # the service manager, confirmed or rolled back; never a server forked by the command.
    add_library(nexus_install STATIC src/server/install.cpp)
    target_include_directories(nexus_install PUBLIC src)
    target_compile_options(nexus_install PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_install PUBLIC nexus_supervision nexus_handover nexus_builds nexus_store)
    if(APPLE)
        target_link_libraries(nexus_install PUBLIC "-framework Security")
    endif()
    # The first install from a build tree (server/setup.h, docs/setup.md).
    add_library(nexus_setup STATIC src/server/setup.cpp)
    target_include_directories(nexus_setup PUBLIC src)
    target_compile_options(nexus_setup PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_setup PUBLIC nexus_install nexus_supervision nexus_builds nexus_accounts)
    # A check of every AI's driver outside the server's loop (src/server/ai_check.h): check-ais from this process, a
    # harness update's canary and install's canary, which gives each build's drivers that build's own helper. Server
    # parts, not the link: install_canary_functional builds wherever the server's tests do.
    add_library(nexus_ai_check STATIC src/server/ai_check.cpp)
    target_include_directories(nexus_ai_check PUBLIC src)
    target_compile_options(nexus_ai_check PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ai_check PUBLIC nexus_ai_health nexus_builds nexus_install nexus_accounts
        nexus_signin_runner)

    # nexus_ssh and git-connect's primitives (src/server/ssh_call.h): the request's shape, the target's floor and each
    # call's processes as data (a per-call ssh-agent holding one nova-secrets key); and the fleet as the server reads it
    # for the server policy (src/server/fleet_read.h, policy/rules/server/fleet.star). Nothing runs a process here.
    add_library(nexus_ssh_call STATIC src/server/ssh_call.cpp src/server/fleet_read.cpp)
    target_include_directories(nexus_ssh_call PUBLIC src)
    target_compile_options(nexus_ssh_call PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_ssh_call PUBLIC nexus_policy PRIVATE prax::json prax::core)
endif()

# Which mode a start of the one program, nexus, is (src/launch_mode.h): the window, the server, or a helper, from its
# name and its first argument. Pure; built everywhere, as the program is.
add_library(nexus_launch_mode STATIC src/launch_mode.cpp)
target_include_directories(nexus_launch_mode PUBLIC src)
target_compile_options(nexus_launch_mode PRIVATE ${NEXUS_WARNINGS})

# The window's gate for in-app sign-in with the server on another machine (src/signin_gate.h): one loopback listener
# for one callback, on a thread of its own. Built everywhere, Windows included, where the window runs.
find_package(Threads REQUIRED)
add_library(nexus_signin_gate STATIC src/signin_gate.cpp)
target_include_directories(nexus_signin_gate PUBLIC src)
target_compile_options(nexus_signin_gate PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_signin_gate PUBLIC nexus_sync Threads::Threads)
if(WIN32)
    target_link_libraries(nexus_signin_gate PUBLIC ws2_32)
endif()

# The window's hitch detector (src/hitch.h): each frame's main-thread work against the budget, its phases, a fixed ring
# of hitches and the log. No OS, no time (the clock is passed in), no Prax.
add_library(nexus_hitch STATIC src/hitch.cpp)
target_include_directories(nexus_hitch PUBLIC src)
target_compile_options(nexus_hitch PRIVATE ${NEXUS_WARNINGS})

# The images a reply names (src/image_check.h, src/reply_images.h): what their bytes are, and the window's record of
# each one it asked the server for, shown or refused. No OS, no time, no Prax, so the model job builds its trace alone.
add_library(nexus_reply_images STATIC src/image_check.cpp src/reply_images.cpp src/image_clip.cpp)
target_include_directories(nexus_reply_images PUBLIC src)
target_compile_options(nexus_reply_images PRIVATE ${NEXUS_WARNINGS})

# The UI voice's session (src/ui_audio_session.h): when its worker opens, feeds and lets go of the output, a refusal
# and a lost output among them. No OS, no time (the clock is passed in), no Prax. models/UiAudio.tla is its model.
add_library(nexus_ui_audio_session STATIC src/ui_audio_session.cpp)
target_include_directories(nexus_ui_audio_session PUBLIC src)
target_compile_options(nexus_ui_audio_session PRIVATE ${NEXUS_WARNINGS})

# A UI sound cue and its synthesis (src/ui_audio_cue.h): what the voice renders for each `sounds` entry, and its level.
# No OS, no time, no Prax, so the unit tests render and measure a cue exactly as the window plays it.
add_library(nexus_ui_audio_cue STATIC src/ui_audio_cue.cpp)
target_include_directories(nexus_ui_audio_cue PUBLIC src)
target_compile_options(nexus_ui_audio_cue PRIVATE ${NEXUS_WARNINGS})

# Which conversations are quiet (src/sound_choices.h): the person's /quiet and /loud, per conversation of a server, for
# the window's sounds on every client (src/ui_sounds.h). No OS, no time, no Prax.
add_library(nexus_sound_choices STATIC src/sound_choices.cpp)
target_include_directories(nexus_sound_choices PUBLIC src)
target_compile_options(nexus_sound_choices PRIVATE ${NEXUS_WARNINGS})

# The Linux UI output's stream (src/ui_audio_pcm.h): PulseAudio's simple API, else ALSA, reached through a seam of
# dlopen and dlsym, and the pump that feeds it. No OS, no time, no Prax, so its unit test drives each library's stream
# with fake functions on every platform; src/ui_audio_linux.cpp is the window's real loader on Linux.
add_library(nexus_ui_audio_pcm STATIC src/ui_audio_pcm.cpp)
target_include_directories(nexus_ui_audio_pcm PUBLIC src)
target_compile_options(nexus_ui_audio_pcm PRIVATE ${NEXUS_WARNINGS})
find_package(Threads REQUIRED)
target_link_libraries(nexus_ui_audio_pcm PUBLIC Threads::Threads)

# The Android UI output's stream (src/ui_audio_aaudio.h): an AAudio playback stream of the system's own sounds, reached
# through a seam of AAudio's functions. No OS, no time, no Prax, so its unit test drives it with fakes on every platform;
# src/ui_audio_android.cpp hands it the NDK's AAudio in the Android app (cmake/android.cmake).
add_library(nexus_ui_audio_aaudio STATIC src/ui_audio_aaudio.cpp)
target_include_directories(nexus_ui_audio_aaudio PUBLIC src)
target_compile_options(nexus_ui_audio_aaudio PRIVATE ${NEXUS_WARNINGS})

# The sprint board's scrolling (src/scroll_glide.h), and the phone list's under the finger (src/finger_scroll.h): the
# curves and the scrollers. No OS, no time, no Prax, so that the model job builds their trace walks alone.
add_library(nexus_scroll STATIC src/scroll_glide.cpp src/finger_scroll.cpp)
target_include_directories(nexus_scroll PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_options(nexus_scroll PRIVATE ${NEXUS_WARNINGS})

# A finger's drag as a pan where Prax makes none (src/touch_pan.h, Android's window): the events a window takes in place
# of a finger's. Prax's event headers only, no Prax library, no OS, no time: the model job builds its trace walk
# (tests/model/touch_pan_walk.cpp, models/TouchPan.tla) alone.
add_library(nexus_touch_pan STATIC src/touch_pan.cpp)
target_include_directories(nexus_touch_pan PUBLIC src)
target_include_directories(nexus_touch_pan SYSTEM PUBLIC $<TARGET_PROPERTY:pr_app,INTERFACE_INCLUDE_DIRECTORIES>
    $<TARGET_PROPERTY:pr_core,INTERFACE_INCLUDE_DIRECTORIES>)
target_compile_options(nexus_touch_pan PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_touch_pan PUBLIC nexus_scroll)

# nexus's settings files (src/config.h), the window's ~/.nexus/client/config and nexus-server's
# ~/.nexus/server/config: the parsing only. No OS, no time.
add_library(nexus_config STATIC src/config.cpp)
target_include_directories(nexus_config PUBLIC src)
target_compile_options(nexus_config PRIVATE ${NEXUS_WARNINGS})

# What a terminal tab's shell is (src/terminal_launch.h): the login shell on macOS and Linux, a WSL2 bash on Windows, and
# what the probe of WSL2 found. No OS, no time, no Prax, so it builds and is unit-tested everywhere, Windows included.
# With it, where the window finds the programs it starts (src/launch_paths.h): /usr/bin/ssh, and wsl.exe in System32.
add_library(nexus_terminal_launch STATIC src/terminal_launch.cpp src/launch_paths.cpp)
target_include_directories(nexus_terminal_launch PUBLIC src)
target_compile_options(nexus_terminal_launch PRIVATE ${NEXUS_WARNINGS})

# What a terminal tab's shell runs, for its label (src/foreground.h): sysctl on macOS, /proc on Linux, and on Windows
# WSL2's /proc through one helper (src/wsl_foreground.h, models/WslForeground.tla), whose life and the parsing of what it
# says are pure. No Prax, so it builds and is tested everywhere.
add_library(nexus_foreground STATIC src/foreground.cpp src/wsl_foreground.cpp)
target_include_directories(nexus_foreground PUBLIC src)
target_compile_options(nexus_foreground PRIVATE ${NEXUS_WARNINGS})

# Synchronization of a terminal tab's foreground process group between the background poll thread and the frame thread
# (src/terminal_watch.h, models/TerminalWatch.tla). No OS, no time, no Prax, so it builds and is unit-tested everywhere.
add_library(nexus_terminal_watch STATIC src/terminal_watch.cpp)
target_include_directories(nexus_terminal_watch PUBLIC src)
target_compile_options(nexus_terminal_watch PRIVATE ${NEXUS_WARNINGS})

# Where the in-app ssh keeps the device's key (src/link/device_key_store.h, models/DeviceKeyMigration.tla): the move of
# an old key file into a secret store (the Keychain on iOS), over a store, a file and crypto passed in. No OS but the
# POSIX key file, no crypto, no time, so it builds and is unit-tested everywhere (tests/link device_key_unit) and walked
# for its traces (tests/model device_key_walk); the iOS and Android links link it. Not on Windows, which has no in-app
# ssh.
if(NOT WIN32)
    add_library(nexus_device_key STATIC src/link/device_key_store.cpp)
    target_include_directories(nexus_device_key PUBLIC src)
    target_compile_options(nexus_device_key PRIVATE ${NEXUS_WARNINGS})
endif()

# The relay (src/relay/relay_wire.h): how the native window on Windows reaches nexus-server through the link run inside
# WSL2 (nexus-link-relay): its frames, both ends as bytes in and out, and the window's side of the relays' life
# (relay_life.h, models/RelayLife.tla). No OS, no time, so it builds and is unit-tested
# everywhere; the relay itself is built with the link (below), and the window's port over wsl.exe on Windows.
add_library(nexus_relay_wire STATIC src/relay/relay_wire.cpp src/relay/relay_ends.cpp src/relay/relay_life.cpp
    src/relay/relay_words.cpp)
target_include_directories(nexus_relay_wire PUBLIC src)
target_compile_options(nexus_relay_wire PRIVATE ${NEXUS_WARNINGS})
target_link_libraries(nexus_relay_wire PUBLIC nexus_sync)

# The formats across versions as schema's variable tables (schema/Nexus.schema), generated and checked in under
# schema/gen: the library nexus_wire, and the target schema_generate that regenerates it at the pinned schema commit.
include(cmake/schema.cmake)

if(NEXUS_WINDOW_LOGIC)
    # The window's logic that runs without a window: the AI and machine lists' parsing (and the command that prints
    # them), a terminal tab's label in ssh (remote.h), the saved tab order, the window's home and config (client_home.h),
    # and the sprint tab's (where the board is served, which events go to it, the script nexus adds to it).
    add_library(nexus_window_logic STATIC src/command.cpp src/remote.cpp src/sprint.cpp src/tab_order.cpp
        src/client_home.cpp src/client_restart.cpp src/server_choice.cpp src/frame_trace.cpp
        src/transcript_find.cpp src/bus_line.cpp src/peer_talk.cpp)
    target_include_directories(nexus_window_logic PUBLIC src)
    target_compile_options(nexus_window_logic PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_window_logic PUBLIC nexus_config nexus_model nexus_accounts nexus_sync nexus_scroll prax::app prax::json prax::process prax::process_select prax::core_cpp)
    if(WIN32)
        # /restart's new window's command line, quoted as the relay's is (src/relay/relay_words.h windowsCommandLine).
        target_link_libraries(nexus_window_logic PUBLIC nexus_relay_wire ws2_32)
    endif()
endif()

if(NEXUS_WINDOW)
    # The window's tree over Prax's UI context and Studio Kit: built by the app, and headless by tests/window/.
    # The help sheet's banner (docs/nexus-banner.png), carried in the program as bytes: nothing is read from docs/ or the
    # network at run time (cmake/embed_file.cmake).
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp
        COMMAND ${CMAKE_COMMAND} -DIN=${PROJECT_SOURCE_DIR}/docs/nexus-banner.png
            -DOUT=${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp -DNAME=kHelpBanner
            -P ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        DEPENDS ${PROJECT_SOURCE_DIR}/docs/nexus-banner.png ${PROJECT_SOURCE_DIR}/cmake/embed_file.cmake
        COMMENT "Embedding the help sheet's banner" VERBATIM)
    add_library(nexus_view STATIC src/view.cpp src/clip_write.cpp src/chat_markdown.cpp src/chat_selection.cpp src/window_app.cpp src/native_tabs.cpp src/font_prefetch.cpp src/help_sheet.cpp
        src/ui_layer.cpp src/client_bundle.cpp ${CMAKE_CURRENT_BINARY_DIR}/generated/help_banner.cpp)
    target_include_directories(nexus_view PUBLIC src "${CMAKE_CURRENT_BINARY_DIR}/generated")
    # The version the help sheet shows (help_sheet.cpp helpSheetOf; window.star help.version_format words it).
    target_compile_definitions(nexus_view PRIVATE NEXUS_VERSION="${PROJECT_VERSION}")
    target_compile_options(nexus_view PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_view PUBLIC nexus_policy nexus_window_logic nexus_hitch nexus_reply_images
        prax::image_select prax::compress_select prax::markdown prax::studio_kit prax::ui prax::ui_cpp prax::layout prax::font prax::font_select prax::text prax::text_select prax::draw prax::app prax::core_cpp)

    # The terminal tabs' shells over Prax's terminal (view.h Terminals): built by the app, and run by the functional test.
    add_library(nexus_terminals STATIC src/terminals.cpp)
    target_include_directories(nexus_terminals PUBLIC src)
    target_compile_options(nexus_terminals PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_terminals PUBLIC nexus_view nexus_terminal_launch nexus_terminal_watch nexus_foreground
        prax::studio_terminal prax::process prax::process_select prax::vterm prax::core prax::core_cpp)

    # The sprint tab's page over Prax's HTML view, scripts and network (view.h Board): built by the app, and run by the
    # functional test on pages it serves from memory.
    add_library(nexus_board STATIC src/board.cpp)
    target_compile_definitions(nexus_board PRIVATE NEXUS_DISPLAY_VERSION="v${PROJECT_VERSION}")
    target_include_directories(nexus_board PUBLIC src)
    target_compile_options(nexus_board PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_board PUBLIC nexus_view prax::html prax::html_quickjs prax::svg_quickjs prax::url_quickjs
        prax::dom prax::fetch prax::fetch_select prax::net prax::net_select prax::tls prax::tls_select prax::http prax::http_select prax::task_select
        prax::image_select prax::compress_select prax::text prax::text_select prax::font prax::font_select prax::draw
        prax::layout prax::ui prax::studio_kit prax::app prax::core_cpp)

    # What the window does around the view each frame (src/frame_host.h), and its links opened in the system's browser
    # off the frame thread (src/url_opener.h), and what it keeps in its home (src/client_home_keep.h): built by the app,
    # and driven by the frame-budget test.
    add_library(nexus_frame STATIC src/frame_host.cpp src/client_home_keep.cpp src/url_opener.cpp src/window_lock.cpp
        src/signin_forward.cpp)
    target_include_directories(nexus_frame PUBLIC src)
    target_compile_options(nexus_frame PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_frame PUBLIC nexus_view nexus_terminals nexus_board nexus_sync nexus_hitch
        nexus_signin_gate Threads::Threads)
    if(WIN32)
        target_link_libraries(nexus_frame PUBLIC shell32 ole32)
    elseif(APPLE)
        # Launch Services opens the links (url_opener.cpp systemBrowser).
        target_link_libraries(nexus_frame PUBLIC "-framework CoreServices" "-framework CoreFoundation")
    endif()
endif()

if(NEXUS_LINK)
    # The link over mosh's transport: its sessions (both ends), the ssh bootstrap, and the window's link thread.
    add_library(nexus_link STATIC src/link/mosh_link.cpp src/link/bootstrap.cpp src/link/client.cpp)
    target_include_directories(nexus_link PUBLIC src)
    target_compile_options(nexus_link PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_link PUBLIC nexus_sync nexus_window_logic mosh_transport)

    # The server the window talks to with --server: headless, on the machine that keeps going.
    add_library(nexus_bus STATIC src/server/bus_listener.cpp src/server/bus_frame.cpp src/server/bus_attachment.cpp
        src/server/bus_grants.cpp src/server/bus_inbox.cpp src/server/bus_sprint.cpp)
    target_compile_options(nexus_bus PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_bus PUBLIC nexus_link nexus_builds nexus_drivers)
    # A harness update's real ports: programs run with a deadline (runCommand), links read and flipped, copies kept.
    add_library(nexus_harness_update_posix STATIC src/server/harness_update_posix.cpp)
    target_compile_options(nexus_harness_update_posix PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_harness_update_posix PUBLIC nexus_harness_update nexus_window_logic)
    # The server's test seams (src/server/test_seams.h): inert in the shipped program, which links test_seams_off.cpp
    # alone; read only by nexus-server-seams below, a test's alone. One file each, so that a program built with
    # test_seams_on.cpp never takes test_seams_off.cpp from its archive.
    add_library(nexus_test_seams_off STATIC src/server/test_seams_off.cpp)
    target_include_directories(nexus_test_seams_off PUBLIC src)
    target_compile_options(nexus_test_seams_off PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_test_seams_off PUBLIC nexus_store)
    add_library(nexus_server STATIC src/server/server.cpp src/server/one_home_command.cpp)
    target_compile_options(nexus_server PRIVATE ${NEXUS_WARNINGS})
    target_compile_definitions(nexus_server PRIVATE NEXUS_CLAUDE_AUTH_SHA256="${NEXUS_CLAUDE_AUTH_SHA256}"
        NEXUS_VERSION="${PROJECT_VERSION}")
    target_link_libraries(nexus_server PUBLIC nexus_bus nexus_policy nexus_link nexus_durable nexus_drivers nexus_config_repo nexus_builds
        nexus_signin_runner nexus_handover nexus_supervision nexus_services nexus_install nexus_setup nexus_ai_health nexus_ai_check
        nexus_test_seams_off nexus_house nexus_housekeeping nexus_ui_call nexus_ui_bundle_source nexus_discord_call nexus_bsky_call nexus_mail_call nexus_launch_mode
        nexus_harness_update_posix nexus_terminal_host)
    find_program(NEXUS_GO go HINTS "$ENV{HOME}/sdk/bin" REQUIRED)
    set(roadmap_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/roadmap)
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/nexus-roadmap
        COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                ${NEXUS_GO} build -trimpath -buildvcs=false -o ${CMAKE_CURRENT_BINARY_DIR}/nexus-roadmap .
        WORKING_DIRECTORY ${roadmap_src}
        DEPENDS ${roadmap_src}/go.mod ${roadmap_src}/call.go ${roadmap_src}/main.go ${roadmap_src}/paths.go ${roadmap_src}/roadmap.go ${roadmap_src}/sexp.go
        VERBATIM)
    add_custom_target(nexus_roadmap_tool DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nexus-roadmap)
    set(cairn_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/cairn)
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/nexus-cairn
        COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                ${NEXUS_GO} build -trimpath -buildvcs=false -o ${CMAKE_CURRENT_BINARY_DIR}/nexus-cairn .
        WORKING_DIRECTORY ${cairn_src}
        DEPENDS ${cairn_src}/go.mod ${cairn_src}/main.go ${cairn_src}/call.go ${cairn_src}/store.go
                ${cairn_src}/inspect.go ${cairn_src}/memory.go ${cairn_src}/selftalk.go ${cairn_src}/verify.go
        VERBATIM)
    add_custom_target(nexus_cairn_tool DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nexus-cairn)
    set(reserve_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/reserve)
    # Every source of the helper (run.go and proc_unix.go too, not main.go alone), so a change to any rebuilds it.
    file(GLOB reserve_inputs CONFIGURE_DEPENDS ${reserve_src}/*.go)
    add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/nexus-reserve
        COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                ${NEXUS_GO} build -trimpath -buildvcs=false -o ${CMAKE_CURRENT_BINARY_DIR}/nexus-reserve .
        WORKING_DIRECTORY ${reserve_src}
        DEPENDS ${reserve_src}/go.mod ${reserve_inputs} ${CMAKE_CURRENT_SOURCE_DIR}/tools/capabilities/grants.go
        VERBATIM)
    add_custom_target(nexus_reserve_tool DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nexus-reserve)

    foreach(helper IN ITEMS tools sandbox secrets config sprint nova nightly)
        if(helper STREQUAL "tools")
            set(helper_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/toolkit)
        else()
            set(helper_src ${CMAKE_CURRENT_SOURCE_DIR}/tools/${helper})
        endif()
        file(GLOB_RECURSE helper_inputs CONFIGURE_DEPENDS ${helper_src}/*.go ${helper_src}/go.mod ${helper_src}/go.sum ${helper_src}/*.sql ${helper_src}/*.tmpl ${helper_src}/assets/*)
        add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/nexus-${helper}
            COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                    ${NEXUS_GO} build -trimpath -buildvcs=false -o ${CMAKE_CURRENT_BINARY_DIR}/nexus-${helper} .
            WORKING_DIRECTORY ${helper_src}
            DEPENDS ${helper_inputs} ${CMAKE_CURRENT_SOURCE_DIR}/tools/capabilities/grants.go ${CMAKE_CURRENT_SOURCE_DIR}/tools/capabilities/registry.go
                    ${CMAKE_CURRENT_SOURCE_DIR}/tools/capabilities/hints.go
            VERBATIM)
        add_custom_target(nexus_${helper}_tool DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nexus-${helper})
    endforeach()
    foreach(dep IN ITEMS sops age-keygen)
        if(dep STREQUAL "sops")
            set(package github.com/getsops/sops/v3/cmd/sops)
        else()
            set(package filippo.io/age/cmd/age-keygen)
        endif()
        set(vault_deps ${CMAKE_CURRENT_SOURCE_DIR}/tools/secrets/deps)
        add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/nexus-${dep}
            COMMAND ${CMAKE_COMMAND} -E env CGO_ENABLED=0 GOTOOLCHAIN=local
                ${NEXUS_GO} build -mod=readonly -trimpath -ldflags=-s\ -w -o ${CMAKE_CURRENT_BINARY_DIR}/nexus-${dep} ${package}
            WORKING_DIRECTORY ${vault_deps}
            DEPENDS ${vault_deps}/go.mod ${vault_deps}/go.sum VERBATIM)
        add_custom_target(nexus_${dep}_bin DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/nexus-${dep})
        add_dependencies(nexus_secrets_tool nexus_${dep}_bin)
    endforeach()
    # The server mode of the one program (src/server/main.cpp nexusServerMain), linked into nexus below.
    add_library(nexus_server_main STATIC src/server/main.cpp)
    target_compile_options(nexus_server_main PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_server_main PUBLIC nexus_server nexus_launch_mode nexus_mock_provider nexus_house)
    # The window's link for the native window on Windows, run inside WSL2 (src/link/relay_main.cpp, relay/relay_wire.h):
    # the one program under the name nexus-link-relay.
    add_library(nexus_link_relay_main STATIC src/link/relay_main.cpp)
    target_compile_options(nexus_link_relay_main PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_link_relay_main PUBLIC nexus_link nexus_relay_wire)
    # A test's alone, never shipped: nexus-server built to write each forwarded sign-in callback's query to its log, the
    # reversed witness that link_e2e_signin's search of server.log finds such a leak (link_e2e_signin_leaky). Built
    # only as link_e2e's dependency.
    add_library(nexus_server_leaky STATIC EXCLUDE_FROM_ALL src/server/server.cpp src/server/one_home_command.cpp)
    target_compile_options(nexus_server_leaky PRIVATE ${NEXUS_WARNINGS})
    target_compile_definitions(nexus_server_leaky PRIVATE NEXUS_LEAKY_SIGNIN_WITNESS=1
        NEXUS_CLAUDE_AUTH_SHA256="${NEXUS_CLAUDE_AUTH_SHA256}" NEXUS_VERSION="${PROJECT_VERSION}")
    target_link_libraries(nexus_server_leaky PUBLIC nexus_bus nexus_policy nexus_link nexus_durable nexus_drivers nexus_config_repo
        nexus_builds nexus_signin_runner nexus_handover nexus_supervision nexus_services nexus_install nexus_setup nexus_ai_health nexus_ai_check
        nexus_test_seams_off nexus_house nexus_housekeeping nexus_ui_call nexus_ui_bundle_source nexus_discord_call nexus_bsky_call nexus_mail_call nexus_launch_mode
        nexus_harness_update_posix nexus_terminal_host)
    add_library(nexus_server_main_leaky STATIC EXCLUDE_FROM_ALL src/server/main.cpp)
    target_compile_options(nexus_server_main_leaky PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_server_main_leaky PUBLIC nexus_server_leaky nexus_launch_mode nexus_mock_provider nexus_house)
    add_executable(nexus-server-leaky EXCLUDE_FROM_ALL tests/link/server_leaky_main.cpp)
    target_compile_options(nexus-server-leaky PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus-server-leaky PRIVATE nexus_server_main_leaky)
    # A test's alone, never shipped: the server mode of the one program with its test seams read from the environment
    # (src/server/test_seams.h), for the functional tests that set them. Built only as their dependency.
    add_executable(nexus-server-seams EXCLUDE_FROM_ALL tests/link/server_seams_main.cpp src/server/test_seams_on.cpp
        src/server/flush_gate.cpp)
    target_compile_options(nexus-server-seams PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus-server-seams PRIVATE nexus_server_main)
endif()

# The one program, nexus (docs/builds.md "One program", src/nexus_main.cpp): the window by default, the server with
# the server word (`nexus server <verb>`) or under the name nexus-server, and the helpers under theirs
# (src/launch_mode.h). Where there is a window (macOS, Windows, a Linux desktop built with NEXUS_WINDOW=ON) it is the
# app; where there is none (a Linux server, and inside WSL2) it is the server alone, a plain program.
set(NEXUS_PROGRAM_CLIENT OFF)
if(NEXUS_WINDOW AND (APPLE OR WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    set(NEXUS_PROGRAM_CLIENT ON)
endif()
if(NEXUS_PROGRAM_CLIENT)
    # The app: on macOS a real bundle, Nexus.app, whose executable is Nexus; on Windows a GUI program (no console window
    # opens at launch, so launch shows nothing), which still starts at main(). The system's part of the overlay is
    # src/platform.h.
    if(APPLE)
        # A build tree that built the window before the one program holds nexus.app, and on a case-insensitive disk
        # (macOS's default) the build writes Nexus.app into it and the folder keeps its old name: the program's resolved
        # path is then .../nexus.app/Contents/MacOS/Nexus, and a placed build staged from it would be the same. The
        # bundle gets its name's case here, before anything is built into it (CI's build directories are kept across
        # main and pull requests).
        file(GLOB nexus_tree_apps RELATIVE "${CMAKE_CURRENT_BINARY_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/*.app")
        foreach(app IN LISTS nexus_tree_apps)
            string(TOLOWER "${app}" app_lower)
            if(app_lower STREQUAL "nexus.app" AND NOT app STREQUAL "Nexus.app")
                file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/${app}" "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app.renaming")
                file(RENAME "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app.renaming" "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app")
                message(STATUS "Renamed the build tree's ${app} to Nexus.app")
            endif()
        endforeach()
        if(EXISTS "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app/Contents/MacOS")
            file(GLOB nexus_tree_programs RELATIVE "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app/Contents/MacOS"
                "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app/Contents/MacOS/*")
            foreach(program IN LISTS nexus_tree_programs)
                if(program STREQUAL "nexus")
                    # The window's executable from before the one program: the link writes Nexus in its place.
                    file(REMOVE "${CMAKE_CURRENT_BINARY_DIR}/Nexus.app/Contents/MacOS/nexus")
                endif()
            endforeach()
        endif()
        add_executable(nexus MACOSX_BUNDLE src/nexus_main.cpp src/main.cpp src/platform_mac.mm src/lock_mac.mm
            src/key_forward_mac.mm)
        # The app icon (docs/icon/nexus.icns, Stella's), copied into Nexus.app/Contents/Resources; cmake/Info.plist.in
        # names it by CFBundleIconFile.
        target_sources(nexus PRIVATE docs/icon/nexus.icns)
        set_source_files_properties(docs/icon/nexus.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
        # The identity is NEXUS_MAC_SIGN_IDENTITY's (cmake/macos_signing.cmake): client_module.cmake signs the bundle with
        # the resolved NEXUS_MAC_SIGN once the renderer module is packaged in it.
        include(cmake/client_module.cmake)
        set_source_files_properties(src/platform_mac.mm src/key_forward_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        set_source_files_properties(src/lock_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
        # UserNotifications: the system notifications of the sessions that need the person (platform.h).
        target_link_libraries(nexus PRIVATE "-framework AppKit" "-framework CoreGraphics" "-framework LocalAuthentication"
            "-framework UserNotifications")
        # The app is Nexus.app and its executable Nexus (the process's name in Activity Monitor), one program for the
        # window and the server, signed as one identity (cmake/macos_signing.cmake NEXUS_SIGN_ID). The bundle's name
        # and display name (cmake/Info.plist.in, CMake's template with CFBundleDisplayName added) stay nexus, as the
        # app menu's About, Hide and Quit and the window's title (main.cpp) say it.
        set_target_properties(nexus PROPERTIES
            OUTPUT_NAME Nexus
            MACOSX_BUNDLE_INFO_PLIST ${PROJECT_SOURCE_DIR}/cmake/Info.plist.in
            MACOSX_BUNDLE_GUI_IDENTIFIER ${NEXUS_SIGN_ID}
            MACOSX_BUNDLE_BUNDLE_NAME nexus
            MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
            MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION})
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        # The Linux window: a Wayland client over Prax's Wayland backend (src/platform_linux.cpp). The same program is
        # the server (`nexus server ...`, nexus-server), as on macOS. Its notifications go to the desktop over the session
        # bus by the little of D-Bus they need (src/desktop_notify.h), on a socket of their own rather than sd-bus
        # (src/dbus_linux.h), so they work on a desktop without systemd too.
        add_executable(nexus src/nexus_main.cpp src/main.cpp src/platform_linux.cpp src/lock_linux.cpp
            src/overlay_toggle.cpp src/hotkey_portal.cpp src/dbus_linux.cpp src/desktop_notify.cpp)
        # dbus_linux.cpp loads libsystemd's sd-bus at run time (no build dependency): dlopen is in libdl on older glibc.
        target_link_libraries(nexus PRIVATE ${CMAKE_DL_LIBS})
        # The desktop entry names the icon `nexus`, installed into the hicolor theme (docs/icon/linux, Stella's).
        install(TARGETS nexus RUNTIME DESTINATION bin)
        install(FILES linux/nexus.desktop DESTINATION share/applications)
        install(DIRECTORY docs/icon/linux/hicolor DESTINATION share/icons)
    else()
        add_executable(nexus WIN32 src/nexus_main.cpp src/main.cpp src/platform_win.cpp src/lock_win.cpp)
        # The program's icon (docs/icon/nexus.ico, Stella's) is resource 1 of cmake/nexus.rc.in.
        enable_language(RC)
        set(NEXUS_ICON_ICO "${PROJECT_SOURCE_DIR}/docs/icon/nexus.ico")
        configure_file(cmake/nexus.rc.in "${CMAKE_CURRENT_BINARY_DIR}/nexus.rc" @ONLY)
        target_sources(nexus PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/nexus.rc")
        # The window's link on Windows: nexus-link-relay inside WSL2, over wsl.exe (src/relay/relay_port.h).
        target_compile_definitions(nexus PRIVATE NEXUS_RELAY=1)
        target_link_libraries(nexus PRIVATE nexus_relay_port)
        if(MSVC)
            target_link_options(nexus PRIVATE /ENTRY:mainCRTStartup)
        endif()
        # Windows Hello (UserConsentVerifier, C++/WinRT) and the session notices (lock_win.cpp); the notifications'
        # icon and balloon (Shell_NotifyIcon, platform_win.cpp).
        target_link_libraries(nexus PRIVATE windowsapp wtsapi32 shell32)
    endif()
    # The client lock (client_lock.h): the system's authenticator, or with NEXUS_TEST_AUTHENTICATOR (a test build that
    # checks no one, for running and screenshotting the window where no one can touch the sensor; never a release) the
    # stand-in in lock_test_authenticator.cpp.
    # A Release build (any optimised build type, or a multi-config generator, which can build Release) or a signed one
    # is what ships: the stand-in in it is a configure error, not a warning.
    if(NEXUS_TEST_AUTHENTICATOR)
        if(CMAKE_CONFIGURATION_TYPES OR CMAKE_BUILD_TYPE MATCHES "^(Release|RelWithDebInfo|MinSizeRel)$"
                OR (APPLE AND DEFINED NEXUS_MAC_SIGN AND NOT NEXUS_MAC_SIGN STREQUAL "-"))
            message(FATAL_ERROR "NEXUS_TEST_AUTHENTICATOR is ON in a Release, multi-config or signed build "
                "(CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}): the stand-in unlocks with no real check and is never shipped. "
                "Build it as Debug, unsigned, or turn it off.")
        endif()
        message(WARNING "NEXUS_TEST_AUTHENTICATOR is ON: this nexus unlocks with no real check. Never ship it.")
        target_sources(nexus PRIVATE src/lock_test_authenticator.cpp)
        target_compile_definitions(nexus PRIVATE NEXUS_TEST_AUTHENTICATOR=1)
    else()
        # The shipped binary has none of the stand-in: checked after every link, and by the unit test below, which CI runs
        # on its Release build.
        set(nexus_no_stand_in "${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_authenticator.cmake")
        add_custom_command(TARGET nexus POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus> -P ${nexus_no_stand_in}
            VERBATIM)
    endif()
    # The NEXUS_WSL_RELAY hook (main.cpp, Windows): compiled into a test build only, as the stand-in above is; a
    # release never reads the variable.
    if(NEXUS_TEST_WSL_RELAY)
        if(CMAKE_CONFIGURATION_TYPES OR NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
            message(FATAL_ERROR "NEXUS_TEST_WSL_RELAY is ON in a non-Debug or multi-config build "
                "(CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}): the hook runs whatever NEXUS_WSL_RELAY names and is never "
                "shipped. Build it as Debug, or turn it off.")
        endif()
        message(WARNING "NEXUS_TEST_WSL_RELAY is ON: this nexus takes its relay from the environment. Never ship it.")
        target_compile_definitions(nexus PRIVATE NEXUS_TEST_WSL_RELAY=1)
    else()
        add_custom_command(TARGET nexus POST_BUILD
            COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus>
                -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_seams.cmake
            VERBATIM)
    endif()
    # The UI voice plays through a playback-only output (src/ui_audio_output.h): an AudioQueue on macOS, never Prax's
    # default-output unit, which asks macOS for the microphone; Prax's WASAPI backend on Windows; and on Linux a
    # PulseAudio or ALSA stream of nexus's own (src/ui_audio_pcm.h), since Prax has no Linux backend and its default
    # there plays nothing.
    target_sources(nexus PRIVATE src/ui_sounds.cpp src/ui_audio.cpp src/offscreen.cpp)
    if(APPLE)
        target_sources(nexus PRIVATE src/ui_audio_queue.cpp)
        target_link_libraries(nexus PRIVATE "-framework AudioToolbox")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(nexus PRIVATE src/ui_audio_linux.cpp)
        target_link_libraries(nexus PRIVATE nexus_ui_audio_pcm ${CMAKE_DL_LIBS})
    else()
        target_sources(nexus PRIVATE src/ui_audio_prax.cpp)
        target_link_libraries(nexus PRIVATE prax::audio prax::audio_select)
    endif()
    # Every app that ships has its voice and a real output (cmake/ui_audio_packaged.cmake), checked after each link.
    add_custom_command(TARGET nexus POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus> -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake
        VERBATIM)
    target_link_libraries(nexus PRIVATE prax::png nexus_ui_audio_session nexus_ui_audio_cue nexus_sound_choices)
    target_compile_options(nexus PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus PRIVATE nexus_policy nexus_frame nexus_view nexus_terminals nexus_board
        prax::studio_app prax::app_select prax::font_select prax::gpu_select prax::draw_select prax::image_select prax::compress_select)
    if(NEXUS_LINK)
        target_compile_definitions(nexus PRIVATE NEXUS_LINK=1)
        target_link_libraries(nexus PRIVATE nexus_link nexus_sync)
    endif()
elseif(NEXUS_LINK)
    add_executable(nexus src/nexus_main.cpp)
    target_compile_options(nexus PRIVATE ${NEXUS_WARNINGS})
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_sign_program(nexus)
    endif()
endif()
if(TARGET nexus)
    target_link_libraries(nexus PRIVATE nexus_launch_mode)
    if(NEXUS_PROGRAM_CLIENT)
        target_compile_definitions(nexus PRIVATE NEXUS_HAS_CLIENT=1)
    else()
        target_compile_definitions(nexus PRIVATE NEXUS_HAS_CLIENT=0)
    endif()
    if(NEXUS_LINK)
        # The server, in-app sign-in's helper and the relay are modes of this program. Build the helpers beside it.
        # Nexus supervises the optional nightly service. It has no driver binding.
        target_compile_definitions(nexus PRIVATE NEXUS_HAS_SERVER=1 NEXUS_HAS_RELAY=1)
        target_link_libraries(nexus PRIVATE nexus_server_main nexus_signin_open nexus_link_relay_main)
        add_dependencies(nexus nexus_roadmap_tool nexus_cairn_tool nexus_reserve_tool nexus_tools_tool nexus_sandbox_tool
            nexus_secrets_tool nexus_config_tool nexus_sprint_tool nexus_nova_tool nexus_nightly_tool)
        if(NEXUS_SANDBOX_TOOLS)
            add_dependencies(nexus nexus_sandbox_tools)
        endif()
        # The program's other names in the build tree, links to it (launch_mode.h): nexus-server (the server, and what
        # the tests, the mock and the scripts run), nexus-signin-open (the server finds it among its helpers) and
        # nexus-link-relay. Each is a target of that name, which builds the program and makes the link. A build is
        # staged with the same links in its bin/ (docs/builds.md "The layout").
        if(NEXUS_PROGRAM_CLIENT AND APPLE)
            set(nexus_program_in_tree "Nexus.app/Contents/MacOS/Nexus")
        else()
            set(nexus_program_in_tree "nexus")
        endif()
        set(NEXUS_SERVER_PROGRAM "${CMAKE_BINARY_DIR}/nexus-server")
        foreach(name IN ITEMS nexus-server nexus-signin-open nexus-link-relay)
            add_custom_target(${name} ALL
                COMMAND ${CMAKE_COMMAND} -E rm -f "${CMAKE_BINARY_DIR}/${name}"
                COMMAND ${CMAKE_COMMAND} -E create_symlink "${nexus_program_in_tree}" "${CMAKE_BINARY_DIR}/${name}"
                VERBATIM)
            add_dependencies(${name} nexus)
        endforeach()
        # The application's executable finds the helpers in bin/ beside Nexus.app (server/home.h helperDirOf), as in a
        # placed build; in the build tree they are beside it, so bin is a link to the tree itself.
        if(NEXUS_PROGRAM_CLIENT AND APPLE)
            add_custom_target(nexus_tree_bin ALL
                COMMAND ${CMAKE_COMMAND} -E rm -f "${CMAKE_BINARY_DIR}/bin"
                COMMAND ${CMAKE_COMMAND} -E create_symlink "." "${CMAKE_BINARY_DIR}/bin"
                VERBATIM)
            add_dependencies(nexus-server nexus_tree_bin)
            add_dependencies(nexus-signin-open nexus_tree_bin)
        endif()
        add_dependencies(nexus-server-leaky nexus-signin-open)
        set(NEXUS_SIGNIN_OPEN_PROGRAM "${CMAKE_BINARY_DIR}/nexus-signin-open")
    else()
        target_compile_definitions(nexus PRIVATE NEXUS_HAS_SERVER=0 NEXUS_HAS_RELAY=0)
    endif()
endif()
if(NEXUS_SERVER_PARTS AND NOT TARGET nexus-signin-open)
    # Without the one program (a configure without the link, as the sanitizer builds are), in-app sign-in's helper is
    # built on its own for its tests (tests/server signin_functional); never staged.
    add_executable(nexus-signin-open tests/server/signin_open_main.cpp)
    target_compile_options(nexus-signin-open PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus-signin-open PRIVATE nexus_signin_open)
    set(NEXUS_SIGNIN_OPEN_PROGRAM "$<TARGET_FILE:nexus-signin-open>")
endif()

if(WIN32 AND NOT NEXUS_WINDOW)
    # A Windows configure with the window off (-DNEXUS_WINDOW=OFF) still compiles its Windows part,
    # src/platform_win.cpp and src/lock_win.cpp (never linked), so it is held to the same warnings.
    add_library(nexus_platform_win_check OBJECT src/platform_win.cpp src/lock_win.cpp)
    target_compile_options(nexus_platform_win_check PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_platform_win_check PRIVATE prax::surface nexus_model)
endif()

if(WIN32)
    # The window's port to nexus-link-relay in WSL2 (src/relay/relay_port.h): the process, its pipes and threads.
    add_library(nexus_relay_port STATIC src/relay/relay_port_win.cpp)
    target_include_directories(nexus_relay_port PUBLIC src)
    target_compile_options(nexus_relay_port PRIVATE ${NEXUS_WARNINGS})
    target_link_libraries(nexus_relay_port PUBLIC nexus_relay_wire nexus_terminal_launch Threads::Threads)
endif()

enable_testing()
# The TLC model checks (label model: every witness and trace check, and the smaller specs) run on every pull request in
# 2-minute shards (.github/workflows/models.yml), with each check's cap; the nightly runs every shard with the largest instances (model_nightly), and a nightly test has no
# time limit: there, NEXUS_TLC_UNCAPPED=ON drops each check's cap and ctest's timeout, and a check runs until TLC
# finishes. A configure without it (a pull request's, a local run) keeps each check's cap.
option(NEXUS_TLC_UNCAPPED "No time limit on any test: no TLC cap, and every test's TIMEOUT 0 (the nightly)" OFF)
# nexus_tlc_limits(<cap> <cap-var> <timeout-var>): <cap-var> is the cap tlc.cmake applies (0 for none), and
# <timeout-var> the TIMEOUT property for set_tests_properties (empty for none).
function(nexus_tlc_limits cap cap_var timeout_var)
    if(NEXUS_TLC_UNCAPPED)
        set(${cap_var} 0 PARENT_SCOPE)
        set(${timeout_var} "" PARENT_SCOPE)
    else()
        math(EXPR timeout "${cap} + 30")
        set(${cap_var} ${cap} PARENT_SCOPE)
        set(${timeout_var} TIMEOUT ${timeout} PARENT_SCOPE)
    endif()
endfunction()
# nexus_tlc_processors(<workers> <out-var>): the cores ctest reserves for a TLC check (its PROCESSORS), which are its
# workers, no more than the job's share of cores (NEXUS_TLC_CORES, which models.yml sets before its configure from
# the runner's share; tests/model/tlc-workers.cmake cuts the workers to the same count). With ctest -j at that share, a
# check that asks for more than the job has would otherwise wait for slots the job never holds.
function(nexus_tlc_processors workers out_var)
    set(n ${workers})
    set(job_cores "$ENV{NEXUS_TLC_CORES}")
    if(job_cores MATCHES "^[1-9][0-9]*$" AND n GREATER job_cores)
        set(n ${job_cores})
    endif()
    set(${out_var} ${n} PARENT_SCOPE)
endfunction()
# The shipped app has none of the lock's stand-in authenticator (cmake/no_test_authenticator.cmake; CMake option
# NEXUS_TEST_AUTHENTICATOR).
if(TARGET nexus AND NOT NEXUS_TEST_AUTHENTICATOR)
    add_test(NAME nexus_no_test_authenticator
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus> -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_authenticator.cmake)
    set_tests_properties(nexus_no_test_authenticator PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME nexus_no_test_authenticator_detects
        COMMAND ${CMAKE_COMMAND} -DBINARY=${CMAKE_CURRENT_SOURCE_DIR}/cmake/stand_in_markers.cmake
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_authenticator.cmake)
    set_tests_properties(nexus_no_test_authenticator_detects PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "no_test_authenticator:FOUND")
endif()
# The shipped app plays the window's sounds: its voice over a real output (cmake/ui_audio_packaged.cmake), and the
# check fails on a binary whose output is Prax's memory backend (tests/build/ui_audio_planted.txt). With the window only:
# a configure without it (a Linux server, WSL2) builds nexus as the server alone, which has no window and no sounds.
if(TARGET nexus AND NEXUS_WINDOW)
    add_test(NAME build_unit_ui_audio_packaged
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus> -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake)
    set_tests_properties(build_unit_ui_audio_packaged PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME build_unit_ui_audio_packaged_detects
        COMMAND ${CMAKE_COMMAND} -DBINARY=${CMAKE_CURRENT_SOURCE_DIR}/tests/build/ui_audio_planted.txt
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/ui_audio_packaged.cmake)
    set_tests_properties(build_unit_ui_audio_packaged_detects PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "ui_audio_packaged:MISSING")
endif()
# Where a private directory holding a Unix socket is made (src/socket_temp.h, cmake/socket_temp.cmake): both rules answer
# every case of tests/build/socket_temp_cases.txt.
add_executable(socket_temp_unit tests/server/socket_temp_unit.cpp)
target_include_directories(socket_temp_unit PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(socket_temp_unit PRIVATE ${NEXUS_WARNINGS})
add_test(NAME socket_temp_unit COMMAND socket_temp_unit ${CMAKE_CURRENT_SOURCE_DIR}/tests/build/socket_temp_cases.txt)
set_tests_properties(socket_temp_unit PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME build_unit_socket_temp
    COMMAND ${CMAKE_COMMAND} -DCASES=${CMAKE_CURRENT_SOURCE_DIR}/tests/build/socket_temp_cases.txt
        -DRULE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/socket_temp.cmake -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/build/socket_temp_check.cmake)
set_tests_properties(build_unit_socket_temp PROPERTIES LABELS unit TIMEOUT 30)
# The shipped program reads none of the server's test seams (cmake/no_test_seams.cmake, src/server/test_seams.h) or
# NEXUS_WSL_RELAY.
if(TARGET nexus AND (NEXUS_LINK OR WIN32) AND NOT NEXUS_TEST_WSL_RELAY)
    add_test(NAME nexus_no_test_seams
        COMMAND ${CMAKE_COMMAND} -DBINARY=$<TARGET_FILE:nexus> -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_seams.cmake)
    set_tests_properties(nexus_no_test_seams PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME nexus_no_test_seams_detects
        COMMAND ${CMAKE_COMMAND} -DBINARY=${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_seams.cmake
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/no_test_seams.cmake)
    set_tests_properties(nexus_no_test_seams_detects PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "no_test_seams:FOUND")
endif()
# Which mode a start of the one program is, and the arguments it takes (src/launch_mode.h). Pure logic.
add_executable(launch_mode_test tests/build/launch_mode_test.cpp)
target_link_libraries(launch_mode_test PRIVATE nexus_launch_mode)
target_compile_options(launch_mode_test PRIVATE ${NEXUS_WARNINGS})
add_test(NAME build_unit_launch_mode COMMAND launch_mode_test)
set_tests_properties(build_unit_launch_mode PROPERTIES LABELS unit TIMEOUT 30)
# Nexus.app, the one program, is sealed with the one identifier and its Info.plist, as an agent application (no Dock
# icon of its own; the server mode makes no application at all), and the build tree's nexus-server is a link to its
# executable, so the launch agent's supervisor is known to macOS privacy by the bundle's identifier
# (tests/build/app_identity_check.cmake, docs/builds.md "The privacy grant").
if(TARGET nexus-server AND NEXUS_PROGRAM_CLIENT AND CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_test(NAME build_unit_app_identity
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=${NEXUS_SERVER_PROGRAM} -DAPP=$<TARGET_BUNDLE_DIR:nexus> -DID=${NEXUS_SIGN_ID}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/build/app_identity_check.cmake)
    set_tests_properties(build_unit_app_identity PROPERTIES LABELS unit TIMEOUT 30 NEXUS_NEEDS nexus-server)
    add_test(NAME build_unit_app_identity_detects
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=${NEXUS_SERVER_PROGRAM} -DAPP=${CMAKE_BINARY_DIR} -DID=${NEXUS_SIGN_ID}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/build/app_identity_check.cmake)
    set_tests_properties(build_unit_app_identity_detects PROPERTIES LABELS unit TIMEOUT 30 NEXUS_NEEDS nexus-server
        PASS_REGULAR_EXPRESSION "app_identity:FAIL")
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_test(NAME build_unit_macos_local_signing COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_BINARY_DIR}/macos_local_signing_test"
        -P "${PROJECT_SOURCE_DIR}/tests/build/macos_local_signing_check.cmake")
    set_tests_properties(build_unit_macos_local_signing PROPERTIES LABELS unit TIMEOUT 60)
    find_program(NEXUS_PYTHON3 python3 REQUIRED)
    add_test(NAME build_unit_update_client COMMAND "${NEXUS_PYTHON3}" -I
            "${PROJECT_SOURCE_DIR}/tests/build/update_client_test.py" "${PROJECT_SOURCE_DIR}")
    set_tests_properties(build_unit_update_client PROPERTIES LABELS unit TIMEOUT 60)
endif()
# NEXUS_LTO reaches Prax's targets (tests/build/lto_check.cmake): a configure-time record, checked in a moment.
add_test(NAME build_unit_lto COMMAND ${CMAKE_COMMAND} "-DRECORD=${CMAKE_BINARY_DIR}/prax-ipo.txt"
    -P "${PROJECT_SOURCE_DIR}/tests/build/lto_check.cmake")
set_tests_properties(build_unit_lto PROPERTIES LABELS unit TIMEOUT 30)
# The map of the source for the AIs nexus runs names only paths that exist (tests/build/doc_paths_check.cmake), so it
# cannot point at code that moved; the planted page, a missing path among real ones, must fail it.
add_test(NAME build_unit_doc_paths COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
    -DDOC=docs/the-code-that-runs-you.md -P "${PROJECT_SOURCE_DIR}/tests/build/doc_paths_check.cmake")
set_tests_properties(build_unit_doc_paths PROPERTIES LABELS unit TIMEOUT 30)
add_test(NAME build_unit_doc_paths_detects COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
    -DDOC=tests/build/doc_paths_planted.md -P "${PROJECT_SOURCE_DIR}/tests/build/doc_paths_check.cmake")
set_tests_properties(build_unit_doc_paths_detects PROPERTIES LABELS unit TIMEOUT 30
    PASS_REGULAR_EXPRESSION "doc_paths:MISSING src/server/no_such_file\\.cpp\n")
# The server deploy (tools/nexus-deploy-main) copies the claude driver's non-compiled files by the list in
# drivers/claude/package.json and holds no list of its own (tests/build/deploy_driver_files_check.cmake). Reversed
# cases: a package.json list naming a file that is not there (a rename left behind), and a fixed name in the script.
add_test(NAME build_unit_deploy_driver_files COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
    "-DWORK=${CMAKE_BINARY_DIR}/deploy_driver_files" -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_driver_files_check.cmake")
set_tests_properties(build_unit_deploy_driver_files PROPERTIES LABELS unit TIMEOUT 30)
foreach(plant renamed hardcoded)
    add_test(NAME build_unit_deploy_driver_files_detects_${plant} COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/deploy_driver_files_${plant}" -DPLANT=${plant}
        -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_driver_files_check.cmake")
    set_tests_properties(build_unit_deploy_driver_files_detects_${plant} PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "deploy_files:FAIL")
endforeach()

# The same deploy restores the claude driver's node_modules itself, with `npm ci`, when it is missing or its lock changed
# (housekeeping removes a quiet node_modules; tests/build/deploy_node_modules_check.cmake). Reversed case: a block that
# ignores a missing node_modules, as the script did.
if(UNIX)
    add_test(NAME build_unit_deploy_node_modules COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_BINARY_DIR}/deploy_node_modules" -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_node_modules_check.cmake")
    set_tests_properties(build_unit_deploy_node_modules PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME build_unit_deploy_node_modules_detects_skip_missing COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/deploy_node_modules_skip_missing" -DPLANT=skip-missing
        -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_node_modules_check.cmake")
    set_tests_properties(build_unit_deploy_node_modules_detects_skip_missing PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "deploy_nm:FAIL")
endif()

# The same deploy restarts the window onto the new app (never during a sign-in) before it applies the new window
# settings, and records the deployed sha once the window is the new one (tests/build/deploy_window_first_check.cmake;
# v1.0.23, 2026-12-05: the old window refused the new settings and the deploy stopped before the restart). Reversed
# case: the settings applied before the restart, as the script did.
if(UNIX)
    add_test(NAME build_unit_deploy_window_first COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_BINARY_DIR}/deploy_window_first" -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_window_first_check.cmake")
    set_tests_properties(build_unit_deploy_window_first PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME build_unit_deploy_window_first_detects_settings_first COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/deploy_window_first_settings_first" -DPLANT=settings-first
        -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_window_first_check.cmake")
    set_tests_properties(build_unit_deploy_window_first_detects_settings_first PROPERTIES LABELS unit TIMEOUT 30
        PASS_REGULAR_EXPRESSION "deploy_window:FAIL")
    # The same deploy gives the policy runtime every module policy/pyproject.toml names, each imported from the installed
    # copy in a clean venv, and puts the old ones back when one does not import (tests/build/deploy_policy_runtime_check.cmake;
    # v1.0.72, 2026-12-15: three hand-listed modules, wall_floor missed, every new driver failed at its import). Reversed
    # case: the hand-kept list, as the script had it.
    add_test(NAME build_unit_deploy_policy_runtime COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_BINARY_DIR}/deploy_policy_runtime" -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_policy_runtime_check.cmake")
    set_tests_properties(build_unit_deploy_policy_runtime PROPERTIES LABELS unit TIMEOUT 60)
    add_test(NAME build_unit_deploy_policy_runtime_detects_hardcoded COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/deploy_policy_runtime_hardcoded" -DPLANT=hardcoded
        -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_policy_runtime_check.cmake")
    set_tests_properties(build_unit_deploy_policy_runtime_detects_hardcoded PROPERTIES LABELS unit TIMEOUT 60
        PASS_REGULAR_EXPRESSION "deploy_runtime:FAIL")
    add_test(NAME build_unit_deploy_source COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        "-DWORK=${CMAKE_BINARY_DIR}/deploy_source" -P "${PROJECT_SOURCE_DIR}/tests/build/deploy_source_check.cmake")
    set_tests_properties(build_unit_deploy_source PROPERTIES LABELS unit TIMEOUT 30)
endif()

# The policy tool runs on the build machine, so the reload check runs in the desktop trees; an iOS tree builds for a
# simulator or a device, where a test is a program the simulator runner starts (tests/ios). NEXUS_POLICY_TOOL_TESTS
# says which (tests/tiers.txt names these tests where it is on).
set(NEXUS_POLICY_TOOL_TESTS OFF)
if(TARGET nexus_policy AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
    set(NEXUS_POLICY_TOOL_TESTS ON)
    # CHECK is a program of this build, so a cross build (Android's) runs it through its emulator (qemu-aarch64): the
    # kernel's binfmt registration is not there on every runner (amd-3, 2026-12-18), and without it the shell reads the
    # program as a script. EMULATOR is empty in a native build.
    add_executable(policy_reload_test tests/policy/reload.cpp)
    target_link_libraries(policy_reload_test PRIVATE nexus_policy)
    target_compile_options(policy_reload_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_functional_reload COMMAND ${CMAKE_COMMAND}
        "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:policy_reload_test>" "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/policy-reload-test" -P "${PROJECT_SOURCE_DIR}/tests/policy/reload.cmake")
    set_tests_properties(policy_functional_reload PROPERTIES LABELS functional TIMEOUT 30)
    add_test(NAME policy_functional_old_names COMMAND ${CMAKE_COMMAND} "-DTOOL=${policy_tool}"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/policy-old-names" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        -P "${PROJECT_SOURCE_DIR}/tests/policy/old_names.cmake")
    set_tests_properties(policy_functional_old_names PROPERTIES LABELS functional TIMEOUT 30)
    # An applied bundle that is not the one the binary packages: the comparison, and what apply writes from this commit.
    add_executable(policy_stale_bundle_test tests/policy/stale_bundle.cpp)
    target_link_libraries(policy_stale_bundle_test PRIVATE nexus_policy)
    target_compile_options(policy_stale_bundle_test PRIVATE ${NEXUS_WARNINGS})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/policy-stale-bundle-test")
    add_test(NAME policy_unit_stale_bundle COMMAND policy_stale_bundle_test
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/policy-stale-bundle-test")
    add_test(NAME policy_unit_stale_bundle_applied COMMAND ${CMAKE_COMMAND}
        "-DTOOL=${policy_tool}" "-DCHECK=$<TARGET_FILE:policy_stale_bundle_test>" "-DEMULATOR=${CMAKE_CROSSCOMPILING_EMULATOR}" "-DRULES=${PROJECT_SOURCE_DIR}/policy/rules"
        "-DROOT=${CMAKE_CURRENT_BINARY_DIR}/policy-stale-bundle-applied" -P "${PROJECT_SOURCE_DIR}/tests/policy/stale_bundle_apply.cmake")
    set_tests_properties(policy_unit_stale_bundle policy_unit_stale_bundle_applied PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_wall_test tests/policy/wall.cpp)
    target_link_libraries(policy_wall_test PRIVATE nexus_policy)
    target_compile_options(policy_wall_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_wall COMMAND policy_wall_test)
    set_tests_properties(policy_unit_wall PROPERTIES LABELS unit TIMEOUT 30)
    # No privacy permission asked and no guarded folder reached by nexus's own code (tests/wall/privacy_scan.cmake).
    add_test(NAME privacy_unit_scan COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
        -P "${PROJECT_SOURCE_DIR}/tests/wall/privacy_scan.cmake")
    set_tests_properties(privacy_unit_scan PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_quit_test tests/policy/quit_command.cpp)
    target_link_libraries(policy_quit_test PRIVATE nexus_policy)
    target_compile_options(policy_quit_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_quit COMMAND policy_quit_test)
    set_tests_properties(policy_unit_quit PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_window_commands_test tests/policy/window_commands.cpp)
    target_link_libraries(policy_window_commands_test PRIVATE nexus_policy)
    target_compile_options(policy_window_commands_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_window_commands COMMAND policy_window_commands_test)
    set_tests_properties(policy_unit_window_commands PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_slash_send_keys_test tests/policy/slash_send_keys.cpp)
    target_link_libraries(policy_slash_send_keys_test PRIVATE nexus_policy)
    target_compile_options(policy_slash_send_keys_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_slash_send_keys COMMAND policy_slash_send_keys_test)
    set_tests_properties(policy_unit_slash_send_keys PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_close_test tests/policy/close_command.cpp)
    target_link_libraries(policy_close_test PRIVATE nexus_policy)
    target_compile_options(policy_close_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_close COMMAND policy_close_test)
    set_tests_properties(policy_unit_close PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_take_queue_test tests/policy/take_queue.cpp)
    target_link_libraries(policy_take_queue_test PRIVATE nexus_policy)
    target_compile_options(policy_take_queue_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_take_queue COMMAND policy_take_queue_test)
    set_tests_properties(policy_unit_take_queue PROPERTIES LABELS unit TIMEOUT 30)
    # The overlay is fully opaque, shipped and as both fallbacks (Glenn, 2026-12-04: "100% opacity the end. go.").
    add_executable(policy_overlay_opacity_test tests/policy/overlay_opacity.cpp)
    target_link_libraries(policy_overlay_opacity_test PRIVATE nexus_policy)
    target_compile_definitions(policy_overlay_opacity_test PRIVATE NEXUS_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    target_compile_options(policy_overlay_opacity_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_overlay_opacity COMMAND policy_overlay_opacity_test)
    set_tests_properties(policy_unit_overlay_opacity PROPERTIES LABELS unit TIMEOUT 30)
    add_executable(policy_harness_updates_test tests/policy/harness_updates.cpp)
    target_link_libraries(policy_harness_updates_test PRIVATE nexus_policy)
    target_compile_options(policy_harness_updates_test PRIVATE ${NEXUS_WARNINGS})
    add_test(NAME policy_unit_harness_updates COMMAND policy_harness_updates_test)
    set_tests_properties(policy_unit_harness_updates PROPERTIES LABELS unit TIMEOUT 30)
    # The crate's own unit tests, compiled with the archive (cmake/policy.cmake): the window's policy reader compiles
    # an input once, a rejected one included, until the files change. They run on the build machine, so a cross build
    # (Android's, whose policy programs above run through qemu) leaves them to the desktop trees.
    set(NEXUS_POLICY_NATIVE_TESTS OFF)
    if(NOT CMAKE_CROSSCOMPILING)
        set(NEXUS_POLICY_NATIVE_TESTS ON)
        add_test(NAME policy_unit_native COMMAND ${CMAKE_COMMAND} -E env ${policy_cargo_env} "${NEXUS_CARGO}" test
            --release --locked --lib --manifest-path "${policy_crate}/Cargo.toml" --target-dir "${policy_cargo_target}")
        set_tests_properties(policy_unit_native PROPERTIES LABELS unit TIMEOUT 30)
    endif()
endif()
# A preloaded library for functional tests of real files on Linux (tests/fs_fault_shim.c): what a directory sync did,
# and a readdir that fails.
if(LINUX)
    add_library(nexus_fs_fault_shim SHARED tests/fs_fault_shim.c)
    target_link_libraries(nexus_fs_fault_shim PRIVATE ${CMAKE_DL_LIBS})
endif()
add_subdirectory(tests/model)
add_subdirectory(tests/sync)
add_subdirectory(tests/accounts)
add_subdirectory(tests/window)
if(NEXUS_SERVER_PARTS)
    add_subdirectory(tests/store)
    add_subdirectory(tests/driver)
    add_subdirectory(tests/server)
endif()
add_subdirectory(tests/wire)
add_subdirectory(tests/relay)
add_subdirectory(tests/voice)
if(NEXUS_LINK)
    add_subdirectory(tests/link)
    # The mock (docs/mock.md): a real nexus-server with fake AIs, for driving the clients. POSIX, as the fake driver is.
    if(NOT WIN32)
        add_subdirectory(tests/mock)
    endif()
endif()
if(NEXUS_TAILSCALE)
    add_subdirectory(tests/tailscale)
endif()
# The watch's core, its tests and models, and on macOS with the link the phone's relay host (watch/CMakeLists.txt).
# Not in the iOS or Android tree: its models run on the build machine (watch/tests/tlc.cmake), not the target's.
if(NOT WIN32 AND NOT NEXUS_IOS AND NOT NEXUS_ANDROID)
    add_subdirectory(watch)
endif()
# Every program this configure makes is the one program, a test, or on the shrinking list (cmake/one_program.cmake).
include(cmake/one_program.cmake)
# Each test's tier (tier_pr or tier_nightly, cmake/tiers.cmake and tests/tiers.txt), given once every test above is
# registered.
include(cmake/tiers.cmake)
# With NEXUS_TLC_UNCAPPED=ON, the nightly's configure: no test has a time limit (cmake/no_test_timeouts.cmake).
include(cmake/no_test_timeouts.cmake)
# What every test's environment holds (cmake/test_env.cmake): no test server keeps house on its own.
include(cmake/test_env.cmake)
