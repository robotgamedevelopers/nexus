# Scripting Layer S3 (Declarative Starlark Window Views) + S9 (Sprint Dashboard UI) host & verification.
cmake_minimum_required(VERSION 3.20)
project(nexus_game_views LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(views_tests_default OFF)
else()
    set(views_tests_default ON)
endif()
option(NEXUS_VIEWS_TESTS "Build and register scripts/views C++ unit tests and reload bench" ${views_tests_default})
option(NEXUS_VIEWS_MODELS "Register scripts/views & scripts/sprint UI TLA+ model and trace checks" OFF)
option(NEXUS_VIEWS_CARGO_OFFLINE "Build Rust starlark host with cargo --offline" ON)

if(MSVC)
    set(views_warnings /W4 /WX /permissive- /utf-8)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
else()
    set(views_warnings -Wall -Wextra -Wpedantic -Werror)
endif()

find_program(NEXUS_VIEWS_CARGO NAMES cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "/opt/nova/sdk/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
if(NOT NEXUS_VIEWS_CARGO)
    message(FATAL_ERROR "nexus_game_views: cargo not found")
endif()
cmake_path(GET NEXUS_VIEWS_CARGO PARENT_PATH views_cargo_bin)
find_program(NEXUS_VIEWS_RUSTC NAMES rustc
    HINTS "${views_cargo_bin}" "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "/opt/nova/sdk/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin")
if(NOT NEXUS_VIEWS_RUSTC)
    message(FATAL_ERROR "nexus_game_views: rustc not found")
endif()

set(NEXUS_VIEWS_RUST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/rust")
set(NEXUS_VIEWS_CARGO_STAGE "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(NEXUS_VIEWS_CARGO_TARGET "${NEXUS_VIEWS_CARGO_STAGE}")
if(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
    file(TO_CMAKE_PATH "$ENV{NEXUS_CARGO_TARGET_DIR}" NEXUS_VIEWS_CARGO_TARGET)
elseif(DEFINED ENV{GITHUB_ACTIONS} AND DEFINED ENV{RUNNER_NAME})
    if(WIN32)
        file(TO_CMAKE_PATH "$ENV{USERPROFILE}" views_user_home)
        set(NEXUS_VIEWS_CARGO_TARGET "${views_user_home}/.cache/nexus-ci/$ENV{RUNNER_NAME}/views-starlark")
    else()
        set(NEXUS_VIEWS_CARGO_TARGET "$ENV{HOME}/.cache/nexus-ci/$ENV{RUNNER_NAME}/views-starlark")
    endif()
endif()

set(views_cargo_args build --release --locked --manifest-path "${NEXUS_VIEWS_RUST_DIR}/Cargo.toml"
    --target-dir "${NEXUS_VIEWS_CARGO_TARGET}")
if(NEXUS_VIEWS_CARGO_OFFLINE)
    list(APPEND views_cargo_args --offline)
endif()

set(views_rust_triple "")
if(APPLE AND CMAKE_OSX_ARCHITECTURES AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL CMAKE_HOST_SYSTEM_PROCESSOR)
    list(LENGTH CMAKE_OSX_ARCHITECTURES views_arch_count)
    if(views_arch_count EQUAL 1)
        if(CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
            set(views_rust_triple "aarch64-apple-darwin")
        elseif(CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64")
            set(views_rust_triple "x86_64-apple-darwin")
        endif()
    endif()
endif()
if(views_rust_triple)
    list(APPEND views_cargo_args --target "${views_rust_triple}")
    set(views_rust_rel_sub "${views_rust_triple}/release")
else()
    set(views_rust_rel_sub "release")
endif()

if(MSVC)
    set(views_lib_name "nexus_views_starlark.lib")
else()
    set(views_lib_name "libnexus_views_starlark.a")
endif()
set(views_built_lib "${NEXUS_VIEWS_CARGO_TARGET}/${views_rust_rel_sub}/${views_lib_name}")
set(NEXUS_VIEWS_RUST_LIB "${NEXUS_VIEWS_CARGO_STAGE}/${views_rust_rel_sub}/${views_lib_name}")

set(views_env_cmd
    --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS --unset=MAKEFLAGS
    "RUSTC=${NEXUS_VIEWS_RUSTC}")
if(NOT WIN32)
    list(APPEND views_env_cmd "PATH=${views_cargo_bin}:$ENV{PATH}")
endif()
if(DEFINED ENV{RUSTUP_HOME} AND NOT "$ENV{RUSTUP_HOME}" STREQUAL "")
    list(APPEND views_env_cmd "RUSTUP_HOME=$ENV{RUSTUP_HOME}")
endif()
if(DEFINED ENV{CARGO_HOME} AND NOT "$ENV{CARGO_HOME}" STREQUAL "")
    list(APPEND views_env_cmd "CARGO_HOME=$ENV{CARGO_HOME}")
endif()
if(DEFINED ENV{RUSTUP_TOOLCHAIN} AND NOT "$ENV{RUSTUP_TOOLCHAIN}" STREQUAL "")
    list(APPEND views_env_cmd "RUSTUP_TOOLCHAIN=$ENV{RUSTUP_TOOLCHAIN}")
endif()
if(APPLE)
    list(APPEND views_env_cmd "CARGO_PROFILE_RELEASE_STRIP=false")
    if(CMAKE_OSX_DEPLOYMENT_TARGET)
        list(APPEND views_env_cmd "MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    endif()
endif()
if("$ENV{CARGO_BUILD_JOBS}" MATCHES "^[1-9][0-9]*$")
    list(APPEND views_env_cmd "CARGO_BUILD_JOBS=$ENV{CARGO_BUILD_JOBS}")
elseif("$ENV{NOVA_JOB_CORES}" MATCHES "^[1-9][0-9]*$")
    list(APPEND views_env_cmd "CARGO_BUILD_JOBS=$ENV{NOVA_JOB_CORES}")
endif()

set(views_stage_cmd)
set(views_cargo_outputs "${NEXUS_VIEWS_RUST_LIB}")
if(NOT views_built_lib STREQUAL NEXUS_VIEWS_RUST_LIB)
    set(views_stage_cmd
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${NEXUS_VIEWS_CARGO_STAGE}/${views_rust_rel_sub}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${views_built_lib}" "${NEXUS_VIEWS_RUST_LIB}")
    # cargo's own artifact is an output too: its target directory can go without this build directory (as in
    # app/starlark/CMakeLists.txt), and a missing artifact reruns cargo.
    list(APPEND views_cargo_outputs "${views_built_lib}")
endif()

if(NEXUS_VIEWS_CARGO_OFFLINE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/cargo_offline_check.cmake")
    nexus_cargo_require_offline_cache(
        CARGO "${NEXUS_VIEWS_CARGO}"
        RUSTC "${NEXUS_VIEWS_RUSTC}"
        MANIFEST "${NEXUS_VIEWS_RUST_DIR}/Cargo.toml"
        TARGET "${views_rust_triple}"
        LABEL "nexus_game_views"
        ENV ${views_env_cmd})
endif()

add_custom_command(
    OUTPUT ${views_cargo_outputs}
    COMMAND "${CMAKE_COMMAND}" -E env ${views_env_cmd} "${NEXUS_VIEWS_CARGO}" ${views_cargo_args}
    ${views_stage_cmd}
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${NEXUS_VIEWS_RUST_DIR}/Cargo.toml"
        "${NEXUS_VIEWS_RUST_DIR}/Cargo.lock"
        "${NEXUS_VIEWS_RUST_DIR}/src/lib.rs"
    COMMENT "Building starlark-rust S3/S9 views staticlib (${NEXUS_VIEWS_RUST_LIB})"
    VERBATIM)

add_custom_target(nexus_views_rust_build DEPENDS "${NEXUS_VIEWS_RUST_LIB}")

add_library(nexus_views_ffi STATIC IMPORTED GLOBAL)
set_target_properties(nexus_views_ffi PROPERTIES IMPORTED_LOCATION "${NEXUS_VIEWS_RUST_LIB}")
add_dependencies(nexus_views_ffi nexus_views_rust_build)

add_library(nexus_game_views STATIC
    host/views_host.cpp
    host/views_host.h
    host/ffi.h
    host/json_lite.h)
target_include_directories(nexus_game_views PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/host")
target_compile_options(nexus_game_views PRIVATE ${views_warnings})
target_link_libraries(nexus_game_views PUBLIC nexus_views_ffi)

if(APPLE)
    target_link_libraries(nexus_game_views PUBLIC
        "-framework Security"
        "-framework CoreFoundation"
        iconv
        pthread)
elseif(WIN32)
    target_link_libraries(nexus_game_views PUBLIC
        bcrypt ntdll userenv ws2_32 advapi32 synchronization)
else()
    target_link_libraries(nexus_game_views PUBLIC dl pthread m)
endif()

if(NEXUS_VIEWS_TESTS OR NEXUS_VIEWS_MODELS)
    enable_testing()
    add_subdirectory(tests)
endif()
if(NEXUS_VIEWS_MODELS)
    add_subdirectory(models)
endif()
