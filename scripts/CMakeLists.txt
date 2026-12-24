# nexus scripting layer S2 (policy) and S4 (small tools) in Starlark + C++17 host bridge.
cmake_minimum_required(VERSION 3.20)
project(nexus_game LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Default build type" FORCE)
endif()

option(NEXUS_GAME_TESTS "Register Starlark S2+S4 test_*, C++ torture/DST, and hot-path bench checks" ON)
option(NEXUS_GAME_MODELS "Register Game S2+S4 TLA+ model checks" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(game_cxx_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(game_cxx_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(game_cxx_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

find_program(CARGO_BIN cargo REQUIRED HINTS /opt/nova/sdk/bin $ENV{HOME}/sdk/bin $ENV{HOME}/.cargo/bin)
cmake_path(GET CARGO_BIN PARENT_PATH CARGO_BIN_DIR)
find_program(RUSTC_BIN rustc HINTS "${CARGO_BIN_DIR}" REQUIRED)

set(GAME_RUNNER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/runner")
set(GAME_CARGO_TARGET "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(GAME_RUNNER_BIN "${CMAKE_CURRENT_BINARY_DIR}/nexus-game${CMAKE_EXECUTABLE_SUFFIX}")
if(MSVC)
    set(GAME_FFI_NAME "nexus_game_ffi.lib")
else()
    set(GAME_FFI_NAME "libnexus_game_ffi.a")
endif()
set(GAME_FFI_LIB "${CMAKE_CURRENT_BINARY_DIR}/${GAME_FFI_NAME}")

set(game_cargo_env --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS --unset=MAKEFLAGS "RUSTC=${RUSTC_BIN}" "PATH=${CARGO_BIN_DIR}:$ENV{PATH}")
if(DEFINED ENV{GITHUB_ACTIONS} AND DEFINED ENV{RUNNER_NAME})
    set(game_cache_home "$ENV{HOME}")
    if(WIN32)
        set(game_cache_home "$ENV{USERPROFILE}")
    endif()
    set(GAME_CARGO_TARGET "${game_cache_home}/.cache/nexus-ci/$ENV{RUNNER_NAME}/starlark")
    if(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
        set(GAME_CARGO_TARGET "$ENV{NEXUS_CARGO_TARGET_DIR}")
    endif()
    if("$ENV{CARGO_BUILD_JOBS}" MATCHES "^[1-9][0-9]*$")
        list(APPEND game_cargo_env "CARGO_BUILD_JOBS=$ENV{CARGO_BUILD_JOBS}")
    elseif("$ENV{NOVA_JOB_CORES}" MATCHES "^[1-9][0-9]*$")
        list(APPEND game_cargo_env "CARGO_BUILD_JOBS=$ENV{NOVA_JOB_CORES}")
    endif()
elseif(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
    set(GAME_CARGO_TARGET "$ENV{NEXUS_CARGO_TARGET_DIR}")
endif()
if(APPLE)
    list(APPEND game_cargo_env "CARGO_PROFILE_RELEASE_STRIP=false")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../cmake/cargo_offline_check.cmake")
nexus_cargo_require_offline_cache(
    CARGO "${CARGO_BIN}"
    RUSTC "${RUSTC_BIN}"
    MANIFEST "${GAME_RUNNER_DIR}/Cargo.toml"
    LABEL "nexus_game"
    ENV ${game_cargo_env})

add_custom_command(
    # cargo's own artifacts are outputs too: its target directory can go without this build directory (as in
    # app/starlark/CMakeLists.txt), and a missing artifact reruns cargo.
    OUTPUT "${GAME_RUNNER_BIN}" "${GAME_FFI_LIB}"
        "${GAME_CARGO_TARGET}/release/nexus-game${CMAKE_EXECUTABLE_SUFFIX}"
        "${GAME_CARGO_TARGET}/release/${GAME_FFI_NAME}"
    COMMAND "${CMAKE_COMMAND}" -E env ${game_cargo_env}
            "${CARGO_BIN}" build --offline --release --locked
            --manifest-path "${GAME_RUNNER_DIR}/Cargo.toml"
            --target-dir "${GAME_CARGO_TARGET}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${GAME_CARGO_TARGET}/release/nexus-game${CMAKE_EXECUTABLE_SUFFIX}"
            "${GAME_RUNNER_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${GAME_CARGO_TARGET}/release/${GAME_FFI_NAME}"
            "${GAME_FFI_LIB}"
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${GAME_RUNNER_DIR}/Cargo.toml"
        "${GAME_RUNNER_DIR}/Cargo.lock"
        "${GAME_RUNNER_DIR}/src/lib.rs"
        "${GAME_RUNNER_DIR}/src/main.rs"
    COMMENT "Building bounded Starlark S2/S4 runner and staticlib (nexus-game, --offline)"
    VERBATIM)

add_custom_target(nexus_game_runner ALL DEPENDS "${GAME_RUNNER_BIN}" "${GAME_FFI_LIB}")

add_library(nexus_game_ffi_static STATIC IMPORTED GLOBAL)
set_target_properties(nexus_game_ffi_static PROPERTIES IMPORTED_LOCATION "${GAME_FFI_LIB}")
add_dependencies(nexus_game_ffi_static nexus_game_runner)

set(game_sys_libs)
if(APPLE)
    list(APPEND game_sys_libs "-framework Security" "-framework CoreFoundation" iconv pthread)
elseif(WIN32)
    list(APPEND game_sys_libs bcrypt ntdll userenv ws2_32 advapi32 synchronization)
else()
    list(APPEND game_sys_libs dl pthread m)
endif()

if(NEXUS_GAME_TESTS)
    enable_testing()
    # Every self-test under scripts/, on every pull request, with no time limit: each call is held by the evaluator's
    # tick cap (scripts/runner HostEvalLimits, a count, not a time), so a runaway test fails on any runner.
    add_test(NAME game_starlark_tests
             COMMAND "${GAME_RUNNER_BIN}" test "${CMAKE_CURRENT_SOURCE_DIR}")
    # The same load + test held to 100 ms is a wall-clock measurement, not a per-commit gate: label nightly, so
    # per-commit CI (-LE '^nightly$') leaves it to the nightly's v2-nightly-tier.
    add_test(NAME game_starlark_tests_time
             COMMAND "${GAME_RUNNER_BIN}" test "${CMAKE_CURRENT_SOURCE_DIR}" 100)
    set_tests_properties(game_starlark_tests_time PROPERTIES RUN_SERIAL TRUE LABELS "perf;nightly")
    add_test(NAME game_starlark_eval_smoke
             COMMAND "${GAME_RUNNER_BIN}" eval "${CMAKE_CURRENT_SOURCE_DIR}" "policy/credentials.star" "resolve_credentials" [==[{"ai":"emma","owner":"patrick","workspace_org":"mas-bandwidth","op":"ssh","target":"vision"}]==])

    add_executable(nexus_game_torture_fuzz tests/game_torture_fuzz.cpp)
    target_include_directories(nexus_game_torture_fuzz PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_game_torture_fuzz PRIVATE ${game_cxx_warnings})
    target_compile_definitions(nexus_game_torture_fuzz PRIVATE NEXUS_GAME_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(nexus_game_torture_fuzz PRIVATE nexus_game_ffi_static ${game_sys_libs})
    add_test(NAME game_cpp_torture_dst COMMAND nexus_game_torture_fuzz)
    set_tests_properties(game_cpp_torture_dst PROPERTIES TIMEOUT 120)

    # An int over 32 bits stays an exact int as a call argument (json_to_star made it a float).
    add_executable(nexus_game_int64_test tests/game_int64_test.cpp)
    target_include_directories(nexus_game_int64_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_game_int64_test PRIVATE ${game_cxx_warnings})
    target_link_libraries(nexus_game_int64_test PRIVATE nexus_game_ffi_static ${game_sys_libs})
    add_test(NAME game_int64_exact COMMAND nexus_game_int64_test)
    set_tests_properties(game_int64_exact PROPERTIES TIMEOUT 30)

    add_executable(nexus_game_hotpath_bench tests/game_hotpath_bench.cpp)
    target_include_directories(nexus_game_hotpath_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_game_hotpath_bench PRIVATE ${game_cxx_warnings})
    target_compile_definitions(nexus_game_hotpath_bench PRIVATE NEXUS_GAME_ROOT="${CMAKE_CURRENT_SOURCE_DIR}")
    target_link_libraries(nexus_game_hotpath_bench PRIVATE nexus_game_ffi_static ${game_sys_libs})
    add_test(NAME game_cpp_hotpath_bench COMMAND nexus_game_hotpath_bench)
    set_tests_properties(game_cpp_hotpath_bench PROPERTIES TIMEOUT 120)
endif()

if(NEXUS_GAME_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()

set(unified_game_default OFF)
if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(unified_game_default ON)
endif()
option(NEXUS_UNIFIED_GAME "Include S5/S6 fleet, S7-S9 sprint, and S3/S9 views in unified build" ${unified_game_default})
if(NEXUS_UNIFIED_GAME)
    add_subdirectory(fleet)
    add_subdirectory(sprint)
    add_subdirectory(views)
endif()
