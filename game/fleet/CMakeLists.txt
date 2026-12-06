cmake_minimum_required(VERSION 3.20)
project(nexus_game_fleet LANGUAGES NONE)

option(NEXUS_GAME_FLEET_MODELS "Verify GameFleet TLA+ models, witnesses, and bound Starlark traces with TLC" OFF)

find_program(CARGO_BIN cargo HINTS "$ENV{HOME}/sdk/bin" "/opt/nova/sdk/bin" REQUIRED)

set(FLEET_BIN "${CMAKE_CURRENT_BINARY_DIR}/nexus-game-fleet")
add_custom_command(
    OUTPUT "${FLEET_BIN}"
    COMMAND "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${CMAKE_CURRENT_BINARY_DIR}/cargo-target"
            "${CARGO_BIN}" build --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
            --release --locked --offline
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_BINARY_DIR}/cargo-target/release/nexus-game-fleet" "${FLEET_BIN}"
    DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.toml"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/Cargo.lock"
        "${CMAKE_CURRENT_SOURCE_DIR}/harness/src/main.rs"
    COMMENT "Building standalone Starlark harness nexus-game-fleet (offline release)"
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
