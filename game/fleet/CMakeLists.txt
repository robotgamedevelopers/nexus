cmake_minimum_required(VERSION 3.20)
project(nexus_game_fleet LANGUAGES NONE)

option(NEXUS_GAME_FLEET_MODELS "Verify GameFleet TLA+ models, witnesses, and bound Starlark traces with TLC" OFF)
option(NEXUS_GAME_FLEET_OFFLINE "Pass --offline to cargo build" OFF)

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
endif()
if(APPLE)
    list(APPEND fleet_cargo_env "CARGO_PROFILE_RELEASE_STRIP=false")
endif()

set(fleet_cargo_args build --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml" --release --locked)
if(NEXUS_GAME_FLEET_OFFLINE)
    list(APPEND fleet_cargo_args --offline)
endif()

set(FLEET_BIN "${CMAKE_CURRENT_BINARY_DIR}/nexus-game-fleet")
add_custom_command(
    OUTPUT "${FLEET_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E env ${fleet_cargo_env} "CARGO_TARGET_DIR=${fleet_cargo_target}"
            "${CARGO_BIN}" ${fleet_cargo_args}
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${fleet_cargo_target}/release/nexus-game-fleet" "${FLEET_BIN}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/src/main.rs"
    COMMENT "Building standalone Starlark harness nexus-game-fleet (locked release)"
    VERBATIM
)
add_custom_target(nexus_game_fleet_build ALL DEPENDS "${FLEET_BIN}")

add_executable(nexus_game_fleet IMPORTED GLOBAL)
set_target_properties(nexus_game_fleet PROPERTIES IMPORTED_LOCATION "${FLEET_BIN}")
add_dependencies(nexus_game_fleet nexus_game_fleet_build)

enable_testing()
add_test(NAME game_fleet_star_tests COMMAND $<TARGET_FILE:nexus_game_fleet> test "${CMAKE_CURRENT_SOURCE_DIR}")
add_test(NAME game_fleet_reload_bench COMMAND $<TARGET_FILE:nexus_game_fleet> bench "${CMAKE_CURRENT_SOURCE_DIR}")

if(NEXUS_GAME_FLEET_MODELS)
    add_subdirectory(models)
endif()
