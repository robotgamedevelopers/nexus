cmake_minimum_required(VERSION 3.20)
project(nexus_game_fleet LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Default build type" FORCE)
endif()

option(NEXUS_GAME_FLEET_MODELS "Verify GameFleet TLA+ models, witnesses, and bound Starlark traces with TLC" OFF)
option(NEXUS_GAME_FLEET_OFFLINE "Pass --offline to cargo build" ON)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(fleet_cxx_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(fleet_cxx_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(fleet_cxx_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

find_program(CARGO_BIN cargo
    HINTS "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin" "/opt/nova/sdk/bin"
    REQUIRED)

set(fleet_cargo_env)
set(fleet_cargo_target "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
if(DEFINED ENV{GITHUB_ACTIONS} AND DEFINED ENV{RUNNER_NAME})
    cmake_path(GET CARGO_BIN PARENT_PATH fleet_cargo_bin)
    find_program(FLEET_RUSTC rustc HINTS "${fleet_cargo_bin}" REQUIRED)
    list(APPEND fleet_cargo_env --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS "RUSTC=${FLEET_RUSTC}")
    if(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
        set(fleet_cargo_target "$ENV{NEXUS_CARGO_TARGET_DIR}")
    endif()
    if("$ENV{CARGO_BUILD_JOBS}" MATCHES "^[1-9][0-9]*$")
        list(APPEND fleet_cargo_env "CARGO_BUILD_JOBS=$ENV{CARGO_BUILD_JOBS}")
    endif()
elseif(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
    cmake_path(GET CARGO_BIN PARENT_PATH fleet_cargo_bin)
    find_program(FLEET_RUSTC rustc HINTS "${fleet_cargo_bin}" REQUIRED)
    list(APPEND fleet_cargo_env --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS "RUSTC=${FLEET_RUSTC}")
    set(fleet_cargo_target "$ENV{NEXUS_CARGO_TARGET_DIR}")
endif()
if(APPLE)
    list(APPEND fleet_cargo_env "CARGO_PROFILE_RELEASE_STRIP=false")
endif()

set(fleet_cargo_args build --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml" --release --locked)
if(NEXUS_GAME_FLEET_OFFLINE)
    list(APPEND fleet_cargo_args --offline)
endif()

set(FLEET_BIN "${CMAKE_CURRENT_BINARY_DIR}/nexus-game-fleet${CMAKE_EXECUTABLE_SUFFIX}")
if(MSVC)
    set(FLEET_FFI_NAME "nexus_game_fleet_ffi.lib")
else()
    set(FLEET_FFI_NAME "libnexus_game_fleet_ffi.a")
endif()
set(FLEET_FFI_LIB "${CMAKE_CURRENT_BINARY_DIR}/${FLEET_FFI_NAME}")

if(NEXUS_GAME_FLEET_OFFLINE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/cargo_offline_check.cmake")
    if(DEFINED FLEET_RUSTC AND NOT "${FLEET_RUSTC}" STREQUAL "")
        nexus_cargo_require_offline_cache(
            CARGO "${CARGO_BIN}"
            RUSTC "${FLEET_RUSTC}"
            MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
            LABEL "nexus_game_fleet"
            ENV ${fleet_cargo_env})
    else()
        nexus_cargo_require_offline_cache(
            CARGO "${CARGO_BIN}"
            MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
            LABEL "nexus_game_fleet"
            ENV ${fleet_cargo_env})
    endif()
endif()

add_custom_command(
    # cargo's own artifacts are outputs too: its target directory can go without this build directory (as in
    # app/starlark/CMakeLists.txt), and a missing artifact reruns cargo.
    OUTPUT "${FLEET_BIN}" "${FLEET_FFI_LIB}"
        "${fleet_cargo_target}/release/nexus-game-fleet${CMAKE_EXECUTABLE_SUFFIX}"
        "${fleet_cargo_target}/release/${FLEET_FFI_NAME}"
    COMMAND "${CMAKE_COMMAND}" -E env ${fleet_cargo_env} "CARGO_TARGET_DIR=${fleet_cargo_target}"
            "${CARGO_BIN}" ${fleet_cargo_args}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${fleet_cargo_target}/release/nexus-game-fleet${CMAKE_EXECUTABLE_SUFFIX}" "${FLEET_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${fleet_cargo_target}/release/${FLEET_FFI_NAME}" "${FLEET_FFI_LIB}"
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/src/lib.rs"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/src/main.rs"
    COMMENT "Building standalone Starlark harness nexus-game-fleet + staticlib (locked release)"
    VERBATIM
)
add_custom_target(nexus_game_fleet_build ALL DEPENDS "${FLEET_BIN}" "${FLEET_FFI_LIB}")

add_executable(nexus_game_fleet IMPORTED GLOBAL)
set_target_properties(nexus_game_fleet PROPERTIES IMPORTED_LOCATION "${FLEET_BIN}")
add_dependencies(nexus_game_fleet nexus_game_fleet_build)

add_library(nexus_game_fleet_ffi_static STATIC IMPORTED GLOBAL)
set_target_properties(nexus_game_fleet_ffi_static PROPERTIES IMPORTED_LOCATION "${FLEET_FFI_LIB}")
add_dependencies(nexus_game_fleet_ffi_static nexus_game_fleet_build)

set(fleet_sys_libs)
if(APPLE)
    list(APPEND fleet_sys_libs "-framework Security" "-framework CoreFoundation" iconv pthread)
elseif(WIN32)
    list(APPEND fleet_sys_libs bcrypt ntdll userenv ws2_32 advapi32 synchronization)
else()
    list(APPEND fleet_sys_libs dl pthread m)
endif()

enable_testing()
add_test(NAME game_fleet_star_tests COMMAND $<TARGET_FILE:nexus_game_fleet> test "${CMAKE_CURRENT_SOURCE_DIR}")
# The reload budget (the slowest of 10 load + self-test runs under 100 ms) is a wall-clock measurement, not a per-commit
# gate: label nightly, so per-commit CI (-LE '^nightly$') leaves it to the nightly's v2-nightly-tier.
# game_fleet_star_tests above loads and self-tests the same scripts on every pull request.
add_test(NAME game_fleet_reload_bench COMMAND $<TARGET_FILE:nexus_game_fleet> bench "${CMAKE_CURRENT_SOURCE_DIR}")
set_tests_properties(game_fleet_reload_bench PROPERTIES RUN_SERIAL TRUE LABELS "perf;nightly")

add_executable(nexus_fleet_torture_fuzz tests/fleet_torture_fuzz.cpp)
target_include_directories(nexus_fleet_torture_fuzz PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(nexus_fleet_torture_fuzz PRIVATE ${fleet_cxx_warnings})
target_compile_definitions(nexus_fleet_torture_fuzz PRIVATE NEXUS_FLEET_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nexus_fleet_torture_fuzz PRIVATE nexus_game_fleet_ffi_static ${fleet_sys_libs})
add_test(NAME game_fleet_cpp_torture_dst COMMAND nexus_fleet_torture_fuzz)
set_tests_properties(game_fleet_cpp_torture_dst PROPERTIES TIMEOUT 120)

add_executable(nexus_fleet_hotpath_bench tests/fleet_hotpath_bench.cpp)
target_include_directories(nexus_fleet_hotpath_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(nexus_fleet_hotpath_bench PRIVATE ${fleet_cxx_warnings})
target_compile_definitions(nexus_fleet_hotpath_bench PRIVATE NEXUS_FLEET_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nexus_fleet_hotpath_bench PRIVATE nexus_game_fleet_ffi_static ${fleet_sys_libs})
add_test(NAME game_fleet_cpp_hotpath_bench COMMAND nexus_fleet_hotpath_bench)
set_tests_properties(game_fleet_cpp_hotpath_bench PROPERTIES TIMEOUT 120)

if(NEXUS_GAME_FLEET_MODELS)
    add_subdirectory(models)
endif()
