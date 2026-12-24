# Engine Layer A13: Starlark host (app/starlark), built standalone with zero UI/Prax dependency.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_starlark LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Default build type" FORCE)
endif()

if(CMAKE_CROSSCOMPILING)
    set(a13_tests_default OFF)
else()
    set(a13_tests_default ON)
endif()
option(NEXUS_STARLARK_TESTS "Build and register app/starlark tests" ${a13_tests_default})
option(NEXUS_STARLARK_MODELS "Register app/starlark TLA+ model and trace checks" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)
option(NEXUS_STARLARK_CARGO_OFFLINE "Build Rust starlark host with cargo --offline" ON)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(a13_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(a13_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(a13_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

find_program(NEXUS_STARLARK_CARGO NAMES cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin"
          /home/glenn/sdk/bin /Users/glenn/sdk/bin)
if(NOT NEXUS_STARLARK_CARGO)
    message(FATAL_ERROR "nexus_app_starlark: cargo not found")
endif()
cmake_path(GET NEXUS_STARLARK_CARGO PARENT_PATH a13_cargo_bin)
find_program(NEXUS_STARLARK_RUSTC NAMES rustc
    HINTS "${a13_cargo_bin}" "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin"
          /home/glenn/sdk/bin /Users/glenn/sdk/bin)
if(NOT NEXUS_STARLARK_RUSTC)
    message(FATAL_ERROR "nexus_app_starlark: rustc not found")
endif()

set(NEXUS_STARLARK_RUST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rust")
set(NEXUS_STARLARK_CARGO_STAGE "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(NEXUS_STARLARK_CARGO_TARGET "${NEXUS_STARLARK_CARGO_STAGE}")
if(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
    set(NEXUS_STARLARK_CARGO_TARGET "$ENV{NEXUS_CARGO_TARGET_DIR}")
endif()

set(a13_cargo_args build --release --locked --manifest-path "${NEXUS_STARLARK_RUST_DIR}/Cargo.toml"
    --target-dir "${NEXUS_STARLARK_CARGO_TARGET}")
if(NEXUS_STARLARK_CARGO_OFFLINE)
    list(APPEND a13_cargo_args --offline)
endif()

set(a13_rust_triple "")
if(APPLE AND CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL CMAKE_HOST_SYSTEM_PROCESSOR)
    list(LENGTH CMAKE_OSX_ARCHITECTURES a13_arch_count)
    if(a13_arch_count EQUAL 1)
        if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
            set(a13_rust_triple "aarch64-apple-darwin")
        elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
            set(a13_rust_triple "x86_64-apple-darwin")
        endif()
    endif()
endif()
if(a13_rust_triple)
    list(APPEND a13_cargo_args --target "${a13_rust_triple}")
    set(a13_rust_rel_sub "${a13_rust_triple}/release")
else()
    set(a13_rust_rel_sub "release")
endif()

if(MSVC)
    set(a13_lib_name "nexus_starlark.lib")
else()
    set(a13_lib_name "libnexus_starlark.a")
endif()
set(a13_built_lib "${NEXUS_STARLARK_CARGO_TARGET}/${a13_rust_rel_sub}/${a13_lib_name}")
set(NEXUS_STARLARK_RUST_LIB "${NEXUS_STARLARK_CARGO_STAGE}/${a13_rust_rel_sub}/${a13_lib_name}")

set(a13_env_cmd
    --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS
    "RUSTC=${NEXUS_STARLARK_RUSTC}")
if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
    list(APPEND a13_env_cmd "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()

set(a13_stage_cmd)
set(a13_cargo_outputs "${NEXUS_STARLARK_RUST_LIB}")
if(NOT a13_built_lib STREQUAL NEXUS_STARLARK_RUST_LIB)
    set(a13_stage_cmd
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${NEXUS_STARLARK_CARGO_STAGE}/${a13_rust_rel_sub}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${a13_built_lib}" "${NEXUS_STARLARK_RUST_LIB}")
    # cargo's own artifact is an output too. Its target directory (NEXUS_CARGO_TARGET_DIR) is outside this build
    # directory and can go on its own (a runner's disk clean, 2026-12-22): with only the staged copy as the output,
    # ninja would never run cargo here again, so the Rust is never rebuilt and cargo writes no dep-info
    # (.github/area-inputs.py). A missing artifact reruns cargo.
    list(APPEND a13_cargo_outputs "${a13_built_lib}")
endif()

# The default build is --locked --offline. Check only the target being built: a cache
# filled by cargo build has the host's crates and not every other target's. The check
# uses the build's environment (RUSTC) and runs in the build directory, where cargo
# reads .cargo/config.toml. Never fetch silently.
if(NEXUS_STARLARK_CARGO_OFFLINE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/cargo_offline_check.cmake")
    nexus_cargo_require_offline_cache(
        CARGO "${NEXUS_STARLARK_CARGO}"
        RUSTC "${NEXUS_STARLARK_RUSTC}"
        MANIFEST "${NEXUS_STARLARK_RUST_DIR}/Cargo.toml"
        TARGET "${a13_rust_triple}"
        LABEL "nexus_app_starlark"
        ENV ${a13_env_cmd})
endif()

add_custom_command(
    OUTPUT ${a13_cargo_outputs}
    COMMAND "${CMAKE_COMMAND}" -E env ${a13_env_cmd} "${NEXUS_STARLARK_CARGO}" ${a13_cargo_args}
    ${a13_stage_cmd}
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${NEXUS_STARLARK_RUST_DIR}/Cargo.toml"
        "${NEXUS_STARLARK_RUST_DIR}/Cargo.lock"
        "${NEXUS_STARLARK_RUST_DIR}/src/lib.rs"
        "${NEXUS_STARLARK_RUST_DIR}/src/eval_clock.rs"
        "${NEXUS_STARLARK_RUST_DIR}/src/value.rs"
        "${NEXUS_STARLARK_RUST_DIR}/src/ui_arena.rs"
        "${NEXUS_STARLARK_RUST_DIR}/src/game_builtins.rs"
    COMMENT "Building starlark-rust A13 host staticlib (${NEXUS_STARLARK_RUST_LIB})"
    VERBATIM)

add_custom_target(nexus_starlark_rust_build DEPENDS "${NEXUS_STARLARK_RUST_LIB}")

add_library(nexus_starlark_ffi STATIC IMPORTED GLOBAL)
set_target_properties(nexus_starlark_ffi PROPERTIES IMPORTED_LOCATION "${NEXUS_STARLARK_RUST_LIB}")
add_dependencies(nexus_starlark_ffi nexus_starlark_rust_build)

add_library(nexus_app_starlark STATIC
    starlark.cpp
    starlark.h
    ffi.h
    json_lite.h)
target_include_directories(nexus_app_starlark PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(nexus_app_starlark PRIVATE ${a13_warnings})
target_link_libraries(nexus_app_starlark PUBLIC nexus_starlark_ffi)

if(APPLE)
    target_link_libraries(nexus_app_starlark PUBLIC
        "-framework Security"
        "-framework CoreFoundation"
        iconv
        pthread)
elseif(WIN32)
    target_link_libraries(nexus_app_starlark PUBLIC
        bcrypt ntdll userenv ws2_32 advapi32 synchronization)
elseif(ANDROID)
    target_link_libraries(nexus_app_starlark PUBLIC dl m)
else()
    target_link_libraries(nexus_app_starlark PUBLIC dl pthread m)
endif()

if(NEXUS_STARLARK_TESTS OR NEXUS_STARLARK_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_STARLARK_MODELS)
    add_subdirectory(models)
endif()
