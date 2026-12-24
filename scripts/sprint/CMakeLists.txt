# nexus scripting layer S7+S8+S9 (non-UI): Sprint Card Machine, Run Loop, Policy, Playbooks, Non-UI Verbs + C++17 Bridge.
cmake_minimum_required(VERSION 3.20)
project(nexus_game_sprint LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Default build type" FORCE)
endif()

option(NEXUS_SPRINT_TESTS "Build and register scripts/sprint Starlark self-tests, C++ torture/DST, and benchmarks" ON)
option(NEXUS_SPRINT_MODELS "Register scripts/sprint TLA+ model checks and Starlark trace validation" OFF)

if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(sprint_cxx_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(sprint_cxx_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(sprint_cxx_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

find_program(NEXUS_CARGO cargo
    HINTS "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "/opt/nova/sdk/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin"
    REQUIRED)
cmake_path(GET NEXUS_CARGO PARENT_PATH sprint_cargo_bin_dir)
find_program(NEXUS_RUSTC rustc
    HINTS "${sprint_cargo_bin_dir}" "$ENV{CARGO_HOME}/bin" "$ENV{HOME}/sdk/bin" "$ENV{USERPROFILE}/sdk/bin"
          "/opt/nova/sdk/bin" "$ENV{HOME}/.cargo/bin" "$ENV{USERPROFILE}/.cargo/bin"
    REQUIRED)

set(sprint_runner_manifest "${CMAKE_CURRENT_SOURCE_DIR}/runner/Cargo.toml")
set(sprint_cargo_target "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(sprint_runner_bin "${CMAKE_CURRENT_BINARY_DIR}/nexus-game-sprint${CMAKE_EXECUTABLE_SUFFIX}")
if(MSVC)
    set(sprint_ffi_name "nexus_game_sprint_ffi.lib")
else()
    set(sprint_ffi_name "libnexus_game_sprint_ffi.a")
endif()
set(sprint_ffi_lib "${CMAKE_CURRENT_BINARY_DIR}/${sprint_ffi_name}")
set(sprint_repo_root "${CMAKE_CURRENT_SOURCE_DIR}/../..")

set(sprint_cargo_env
    --unset=CC --unset=CXX --unset=CFLAGS --unset=CXXFLAGS --unset=MAKEFLAGS
    "RUSTC=${NEXUS_RUSTC}" "PATH=${sprint_cargo_bin_dir}:$ENV{PATH}")
if(APPLE)
    list(APPEND sprint_cargo_env "CARGO_PROFILE_RELEASE_STRIP=false")
endif()
if(DEFINED ENV{GITHUB_ACTIONS} AND DEFINED ENV{RUNNER_NAME})
    set(sprint_cache_home "$ENV{HOME}")
    if(WIN32)
        set(sprint_cache_home "$ENV{USERPROFILE}")
    endif()
    set(sprint_cargo_target "${sprint_cache_home}/.cache/nexus-ci/$ENV{RUNNER_NAME}/starlark")
    if(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
        set(sprint_cargo_target "$ENV{NEXUS_CARGO_TARGET_DIR}")
    endif()
    if("$ENV{CARGO_BUILD_JOBS}" MATCHES "^[1-9][0-9]*$")
        list(APPEND sprint_cargo_env "CARGO_BUILD_JOBS=$ENV{CARGO_BUILD_JOBS}")
    elseif("$ENV{NOVA_JOB_CORES}" MATCHES "^[1-9][0-9]*$")
        list(APPEND sprint_cargo_env "CARGO_BUILD_JOBS=$ENV{NOVA_JOB_CORES}")
    endif()
elseif(DEFINED ENV{NEXUS_CARGO_TARGET_DIR} AND NOT "$ENV{NEXUS_CARGO_TARGET_DIR}" STREQUAL "")
    set(sprint_cargo_target "$ENV{NEXUS_CARGO_TARGET_DIR}")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/cargo_offline_check.cmake")
nexus_cargo_require_offline_cache(
    CARGO "${NEXUS_CARGO}"
    RUSTC "${NEXUS_RUSTC}"
    MANIFEST "${sprint_runner_manifest}"
    LABEL "nexus_game_sprint"
    ENV ${sprint_cargo_env})

add_custom_command(
    # cargo's own artifacts are outputs too: its target directory can go without this build directory (as in
    # app/starlark/CMakeLists.txt), and a missing artifact reruns cargo.
    OUTPUT "${sprint_runner_bin}" "${sprint_ffi_lib}"
        "${sprint_cargo_target}/release/nexus-game-sprint${CMAKE_EXECUTABLE_SUFFIX}"
        "${sprint_cargo_target}/release/${sprint_ffi_name}"
    COMMAND "${CMAKE_COMMAND}" -E env ${sprint_cargo_env}
        "${NEXUS_CARGO}" build --release --offline --locked
        --manifest-path "${sprint_runner_manifest}"
        --target-dir "${sprint_cargo_target}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${sprint_cargo_target}/release/nexus-game-sprint${CMAKE_EXECUTABLE_SUFFIX}"
        "${sprint_runner_bin}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${sprint_cargo_target}/release/${sprint_ffi_name}"
        "${sprint_ffi_lib}"
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${sprint_runner_manifest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/src/lib.rs"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/src/main.rs"
    COMMENT "Building nexus-game-sprint Starlark runner + staticlib (release, offline, locked)"
    VERBATIM
)
add_custom_target(game_sprint_runner ALL DEPENDS "${sprint_runner_bin}" "${sprint_ffi_lib}")

add_library(nexus_game_sprint_ffi_static STATIC IMPORTED GLOBAL)
set_target_properties(nexus_game_sprint_ffi_static PROPERTIES IMPORTED_LOCATION "${sprint_ffi_lib}")
add_dependencies(nexus_game_sprint_ffi_static game_sprint_runner)

set(sprint_sys_libs)
if(APPLE)
    list(APPEND sprint_sys_libs "-framework Security" "-framework CoreFoundation" iconv pthread)
elseif(WIN32)
    list(APPEND sprint_sys_libs bcrypt ntdll userenv ws2_32 advapi32 synchronization)
else()
    list(APPEND sprint_sys_libs dl pthread m)
endif()

if(NEXUS_SPRINT_TESTS OR NEXUS_SPRINT_MODELS)
    enable_testing()
endif()

if(NEXUS_SPRINT_TESTS)
    add_test(NAME game_sprint_starlark_tests
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" test)
    set_tests_properties(game_sprint_starlark_tests PROPERTIES TIMEOUT 60)

    add_test(NAME game_sprint_reload_bench
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" bench 25)
    # A wall-clock budget (reload + self-tests: median under 100 ms, p95 under 200 ms) is a performance measurement,
    # not a per-commit gate: label nightly, so per-commit CI (-LE '^nightly$') leaves it to the nightly's
    # v2-nightly-tier. game_sprint_starlark_tests above compiles and self-tests the same modules on every pull request.
    set_tests_properties(game_sprint_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE LABELS "perf;nightly")

    add_executable(nexus_sprint_torture_fuzz tests/sprint_torture_fuzz.cpp)
    target_include_directories(nexus_sprint_torture_fuzz PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_sprint_torture_fuzz PRIVATE ${sprint_cxx_warnings})
    target_compile_definitions(nexus_sprint_torture_fuzz PRIVATE NEXUS_SPRINT_REPO_ROOT="${sprint_repo_root}")
    target_link_libraries(nexus_sprint_torture_fuzz PRIVATE nexus_game_sprint_ffi_static ${sprint_sys_libs})
    add_test(NAME game_sprint_cpp_torture_dst COMMAND nexus_sprint_torture_fuzz)
    set_tests_properties(game_sprint_cpp_torture_dst PROPERTIES TIMEOUT 120)

    # An int over 32 bits stays an exact int through store_get and bus_messages (alloc_json made it a float).
    add_executable(nexus_sprint_int64_test tests/sprint_int64_test.cpp)
    target_include_directories(nexus_sprint_int64_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_sprint_int64_test PRIVATE ${sprint_cxx_warnings})
    target_link_libraries(nexus_sprint_int64_test PRIVATE nexus_game_sprint_ffi_static ${sprint_sys_libs})
    add_test(NAME game_sprint_int64_exact COMMAND nexus_sprint_int64_test)
    set_tests_properties(game_sprint_int64_exact PROPERTIES TIMEOUT 30)

    add_executable(nexus_sprint_hotpath_bench tests/sprint_hotpath_bench.cpp)
    target_include_directories(nexus_sprint_hotpath_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    target_compile_options(nexus_sprint_hotpath_bench PRIVATE ${sprint_cxx_warnings})
    target_compile_definitions(nexus_sprint_hotpath_bench PRIVATE NEXUS_SPRINT_REPO_ROOT="${sprint_repo_root}")
    target_link_libraries(nexus_sprint_hotpath_bench PRIVATE nexus_game_sprint_ffi_static ${sprint_sys_libs})
    add_test(NAME game_sprint_cpp_hotpath_bench COMMAND nexus_sprint_hotpath_bench)
    set_tests_properties(game_sprint_cpp_hotpath_bench PROPERTIES TIMEOUT 120)
endif()

if(NEXUS_SPRINT_MODELS)
    add_subdirectory(models)
endif()
