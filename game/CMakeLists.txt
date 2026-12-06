# nexus application/game layer S2 (policy) and S4 (small tools) in Starlark, hosted via bounded starlark-rust 0.14.3.
cmake_minimum_required(VERSION 3.20)
project(nexus_game LANGUAGES NONE)

option(NEXUS_GAME_TESTS "Register Starlark S2+S4 test_* checks" ON)
option(NEXUS_GAME_MODELS "Register Game S2+S4 TLA+ model checks" OFF)
option(NEXUS_TLC_UNCAPPED "No ctest TIMEOUT on a model check" OFF)

find_program(CARGO_BIN cargo REQUIRED HINTS /opt/nova/sdk/bin $ENV{HOME}/sdk/bin $ENV{HOME}/.cargo/bin)
cmake_path(GET CARGO_BIN PARENT_PATH CARGO_BIN_DIR)
find_program(RUSTC_BIN rustc HINTS "${CARGO_BIN_DIR}" REQUIRED)

set(GAME_RUNNER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/runner")
set(GAME_CARGO_TARGET "${CMAKE_CURRENT_BINARY_DIR}/cargo-target")
set(GAME_RUNNER_BIN "${CMAKE_CURRENT_BINARY_DIR}/nexus-game${CMAKE_EXECUTABLE_SUFFIX}")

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
    if("$ENV{NOVA_JOB_CORES}" MATCHES "^[1-9][0-9]*$")
        list(APPEND game_cargo_env "CARGO_BUILD_JOBS=$ENV{NOVA_JOB_CORES}")
    endif()
endif()
if(APPLE)
    list(APPEND game_cargo_env "CARGO_PROFILE_RELEASE_STRIP=false")
endif()

add_custom_command(
    OUTPUT "${GAME_RUNNER_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E env ${game_cargo_env}
            "${CARGO_BIN}" build --offline --release --locked
            --manifest-path "${GAME_RUNNER_DIR}/Cargo.toml"
            --target-dir "${GAME_CARGO_TARGET}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${GAME_CARGO_TARGET}/release/nexus-game${CMAKE_EXECUTABLE_SUFFIX}"
            "${GAME_RUNNER_BIN}"
    DEPENDS "${CMAKE_CURRENT_LIST_FILE}" "${GAME_RUNNER_DIR}/Cargo.toml" "${GAME_RUNNER_DIR}/Cargo.lock" "${GAME_RUNNER_DIR}/src/main.rs"
    COMMENT "Building bounded Starlark S2/S4 runner (nexus-game, --offline)"
    VERBATIM)

add_custom_target(nexus_game_runner ALL DEPENDS "${GAME_RUNNER_BIN}")

if(NEXUS_GAME_TESTS)
    enable_testing()
    add_test(NAME game_starlark_tests
             COMMAND "${GAME_RUNNER_BIN}" test "${CMAKE_CURRENT_SOURCE_DIR}" 100)
    add_test(NAME game_starlark_budget
             COMMAND "${GAME_RUNNER_BIN}" size "${CMAKE_CURRENT_SOURCE_DIR}" 1200 2000)
    add_test(NAME game_starlark_eval_smoke
             COMMAND "${GAME_RUNNER_BIN}" eval "${CMAKE_CURRENT_SOURCE_DIR}" "policy/credentials.star" "resolve_credentials" [==[{"ai":"emma","owner":"patrick","workspace_org":"mas-bandwidth","op":"ssh","target":"vision"}]==])
endif()

if(NEXUS_GAME_MODELS)
    enable_testing()
    add_subdirectory(models)
endif()
