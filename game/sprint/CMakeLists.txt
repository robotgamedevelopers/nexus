# nexus scripting layer S7+S8+S9 (non-UI): Sprint Card Machine, Run Loop, Policy, Playbooks, and Non-UI Verbs.
cmake_minimum_required(VERSION 3.20)
project(nexus_game_sprint LANGUAGES NONE)

option(NEXUS_SPRINT_TESTS "Build and register game/sprint Starlark self-tests and reload benchmark" ON)
option(NEXUS_SPRINT_MODELS "Register game/sprint TLA+ model checks and Starlark trace validation" OFF)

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
endif()

add_custom_command(
    OUTPUT "${sprint_runner_bin}"
    COMMAND "${CMAKE_COMMAND}" -E env ${sprint_cargo_env}
        "${NEXUS_CARGO}" build --release --offline --locked
        --manifest-path "${sprint_runner_manifest}"
        --target-dir "${sprint_cargo_target}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
        "${sprint_cargo_target}/release/nexus-game-sprint${CMAKE_EXECUTABLE_SUFFIX}"
        "${sprint_runner_bin}"
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${sprint_runner_manifest}"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/runner/src/main.rs"
    COMMENT "Building nexus-game-sprint Starlark runner (release, offline, locked)"
    VERBATIM
)
add_custom_target(game_sprint_runner ALL DEPENDS "${sprint_runner_bin}")

if(NEXUS_SPRINT_TESTS OR NEXUS_SPRINT_MODELS)
    enable_testing()
endif()

if(NEXUS_SPRINT_TESTS)
    add_test(NAME game_sprint_starlark_tests
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" test)
    set_tests_properties(game_sprint_starlark_tests PROPERTIES TIMEOUT 60)

    add_test(NAME game_sprint_reload_bench
             COMMAND "${sprint_runner_bin}" --root "${sprint_repo_root}" bench 25)
    set_tests_properties(game_sprint_reload_bench PROPERTIES TIMEOUT 60 RUN_SERIAL TRUE)
endif()

if(NEXUS_SPRINT_MODELS)
    add_subdirectory(models)
endif()
