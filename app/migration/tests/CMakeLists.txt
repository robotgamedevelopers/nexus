if(MSVC)
    set(test_defs _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(v1_to_v2_handover_rehearsal_test v1_to_v2_handover_rehearsal_test.cpp)
target_compile_definitions(v1_to_v2_handover_rehearsal_test PRIVATE ${test_defs})
target_link_libraries(v1_to_v2_handover_rehearsal_test PRIVATE nexus_app_migration_cutover_on)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(v1_to_v2_handover_rehearsal_test PRIVATE Threads::Threads)
target_compile_options(v1_to_v2_handover_rehearsal_test PRIVATE ${app_migration_warnings})

set(run_dir ${CMAKE_CURRENT_BINARY_DIR}/run)
file(MAKE_DIRECTORY
    ${run_dir}/app_migration_unit
    ${run_dir}/v1_to_v2_handover_rehearsal_test
    ${run_dir}/app_migration_dst
    ${run_dir}/app_migration_cutover_refused)

add_test(NAME app_migration_unit
         COMMAND v1_to_v2_handover_rehearsal_test --unit
         WORKING_DIRECTORY ${run_dir}/app_migration_unit)
set_tests_properties(app_migration_unit PROPERTIES LABELS unit TIMEOUT 60)

add_test(NAME v1_to_v2_handover_rehearsal_test
         COMMAND v1_to_v2_handover_rehearsal_test --functional
         WORKING_DIRECTORY ${run_dir}/v1_to_v2_handover_rehearsal_test)
set_tests_properties(v1_to_v2_handover_rehearsal_test PROPERTIES LABELS functional TIMEOUT 60)

add_test(NAME app_migration_dst
         COMMAND v1_to_v2_handover_rehearsal_test --dst --seeds 16
         WORKING_DIRECTORY ${run_dir}/app_migration_dst)
set_tests_properties(app_migration_dst PROPERTIES LABELS functional TIMEOUT 90)

# The same source against the library as configured (NEXUS_ENABLE_CUTOVER off by default): every way into the
# cutover refuses and leaves the v1 tree byte-identical.
add_executable(app_migration_cutover_refused_test v1_to_v2_handover_rehearsal_test.cpp)
target_compile_definitions(app_migration_cutover_refused_test PRIVATE ${test_defs})
target_link_libraries(app_migration_cutover_refused_test PRIVATE nexus_app_migration Threads::Threads)
target_compile_options(app_migration_cutover_refused_test PRIVATE ${app_migration_warnings})
add_test(NAME app_migration_cutover_refused
         COMMAND app_migration_cutover_refused_test --refused
         WORKING_DIRECTORY ${run_dir}/app_migration_cutover_refused)
set_tests_properties(app_migration_cutover_refused PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_migration_walk migration_walk.cpp)
target_compile_definitions(app_migration_walk PRIVATE ${test_defs})
target_link_libraries(app_migration_walk PRIVATE nexus_app_migration_cutover_on)
target_compile_options(app_migration_walk PRIVATE ${app_migration_warnings})

add_executable(app_migration_fuzz_corpus_test fuzz_corpus_test.cpp)
target_link_libraries(app_migration_fuzz_corpus_test PRIVATE nexus_app_migration)
target_compile_definitions(app_migration_fuzz_corpus_test PRIVATE ${test_defs})
target_compile_options(app_migration_fuzz_corpus_test PRIVATE ${app_migration_warnings})
add_test(NAME app_migration_fuzz_corpus_test COMMAND app_migration_fuzz_corpus_test)
set_tests_properties(app_migration_fuzz_corpus_test PROPERTIES LABELS check TIMEOUT 30)

add_library(app_migration_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(app_migration_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_migration_nodiscard_planted_obj PRIVATE ${app_migration_warnings})
target_compile_features(app_migration_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(app_migration_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(app_migration_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_migration_switch_enum_planted_obj PRIVATE ${app_migration_warnings})
target_compile_features(app_migration_switch_enum_planted_obj PRIVATE cxx_std_17)

set(mig_expect_script ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
set(mig_planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(mig_planted_config_arg --config $<CONFIG>)
endif()
set(mig_expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(mig_expect_switch_msg "C4061")
endif()
string(REPLACE ";" "|" mig_nd_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_migration_nodiscard_planted_obj;${mig_planted_config_arg}")
string(REPLACE ";" "|" mig_sw_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_migration_switch_enum_planted_obj;${mig_planted_config_arg}")

add_test(NAME app_migration_nodiscard_planted
         COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${mig_nd_cmd}" -DEXPECT=nodiscard -P ${mig_expect_script})
set_tests_properties(app_migration_nodiscard_planted PROPERTIES LABELS check TIMEOUT 30)

add_test(NAME app_migration_switch_enum_planted
         COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${mig_sw_cmd}" -DEXPECT=${mig_expect_switch_msg} -P ${mig_expect_script})
set_tests_properties(app_migration_switch_enum_planted PROPERTIES LABELS check TIMEOUT 30)

# One lock for every test that builds inside the build directory: core/tests/CMakeLists.txt says why.
set_tests_properties(app_migration_nodiscard_planted app_migration_switch_enum_planted PROPERTIES RESOURCE_LOCK nexus_build_dir)

# ---- The side-by-side importer (row 5.1) ----
# Links the importer alone (not the cutover): if it needed handover.cpp, this would not link.
add_executable(app_migration_importer_test importer_test.cpp)
target_link_libraries(app_migration_importer_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_test)
add_test(NAME app_migration_importer_test COMMAND app_migration_importer_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_test)
set_tests_properties(app_migration_importer_test PROPERTIES LABELS unit TIMEOUT 60)

# Row 5.2: a real-shaped v1.0.80 directory (the current link, the house, streams, a v1 writing during the run).
add_executable(app_migration_importer_real_test importer_real_test.cpp)
target_link_libraries(app_migration_importer_real_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_real_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_real_test)
add_test(NAME app_migration_importer_real_test COMMAND app_migration_importer_real_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_real_test)
set_tests_properties(app_migration_importer_real_test PROPERTIES LABELS unit TIMEOUT 60)
target_link_libraries(app_migration_importer_real_test PRIVATE Threads::Threads)
# The open-file limit, in a process of its own: it lowers the hard limit, which cannot be raised again.
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_fd_limit)
add_test(NAME app_migration_importer_fd_limit COMMAND app_migration_importer_real_test --fd-limit
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_fd_limit)
set_tests_properties(app_migration_importer_fd_limit PROPERTIES LABELS unit TIMEOUT 60)
# A thread plays a v1 that is still running, replacing its roster while imports run (bounded by counts, not time).
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_running_v1)
add_test(NAME app_migration_importer_running_v1 COMMAND app_migration_importer_real_test --functional
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_running_v1)
set_tests_properties(app_migration_importer_running_v1 PROPERTIES LABELS functional TIMEOUT 120)

# v1's server config as v1.0.80 reads it (the dashboard line's id=<id> prefix).
add_executable(app_migration_v1_config_test v1_config_test.cpp)
target_link_libraries(app_migration_v1_config_test PRIVATE nexus_app_migration_v1)
target_compile_options(app_migration_v1_config_test PRIVATE ${app_migration_warnings})
add_test(NAME app_migration_v1_config_test COMMAND app_migration_v1_config_test)
set_tests_properties(app_migration_v1_config_test PROPERTIES LABELS unit TIMEOUT 30)

# Row 5.3: the sessions kind, its records read back with v2's own readers.
add_executable(app_migration_importer_sessions_test importer_sessions_test.cpp)
target_link_libraries(app_migration_importer_sessions_test PRIVATE nexus_app_importer nexus_app_sync)
target_compile_options(app_migration_importer_sessions_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_sessions_test)
add_test(NAME app_migration_importer_sessions_test COMMAND app_migration_importer_sessions_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_sessions_test)
# One session of 50 MiB is written as v1 and read back: 5 s, and 62 s in a Debug build under the sanitizers.
set_tests_properties(app_migration_importer_sessions_test PROPERTIES LABELS unit TIMEOUT 180)

# Row 5.3: the bus kinds (messages, board and files, timers), their records read back with the bus's own codec.
add_executable(app_migration_importer_bus_test importer_bus_test.cpp)
target_link_libraries(app_migration_importer_bus_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_bus_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_bus_test)
add_test(NAME app_migration_importer_bus_test COMMAND app_migration_importer_bus_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_bus_test)
set_tests_properties(app_migration_importer_bus_test PROPERTIES LABELS unit TIMEOUT 60)

# Row 5.3: the dashboards kind, v1's config dashboard lines under v1.0.80's rules, refusals as notices.
add_executable(app_migration_importer_dashboards_test importer_dashboards_test.cpp)
target_link_libraries(app_migration_importer_dashboards_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_dashboards_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_dashboards_test)
add_test(NAME app_migration_importer_dashboards_test COMMAND app_migration_importer_dashboards_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_dashboards_test)
set_tests_properties(app_migration_importer_dashboards_test PROPERTIES LABELS unit TIMEOUT 60)

# What an AI was beside its sessions: duty, ended work, own work, credits, and what v2 has nothing to read yet.
add_executable(app_migration_importer_ai_state_test importer_ai_state_test.cpp)
target_link_libraries(app_migration_importer_ai_state_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_ai_state_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_ai_state_test)
add_test(NAME app_migration_importer_ai_state_test COMMAND app_migration_importer_ai_state_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_ai_state_test)
set_tests_properties(app_migration_importer_ai_state_test PROPERTIES LABELS unit TIMEOUT 60)

# What the server was given: cairns, credential names, build slots, grants, fleet configuration, services.
add_executable(app_migration_importer_given_test importer_given_test.cpp)
target_link_libraries(app_migration_importer_given_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_given_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_given_test)
add_test(NAME app_migration_importer_given_test COMMAND app_migration_importer_given_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_given_test)
set_tests_properties(app_migration_importer_given_test PROPERTIES LABELS unit TIMEOUT 60)


# Kinds 5 and 6: v1's vendor homes and memories, and which conversation each session goes on in.
add_executable(app_migration_importer_homes_test importer_homes_test.cpp)
target_link_libraries(app_migration_importer_homes_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_homes_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_homes_test)
add_test(NAME app_migration_importer_homes_test COMMAND app_migration_importer_homes_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_homes_test)
set_tests_properties(app_migration_importer_homes_test PROPERTIES LABELS unit TIMEOUT 60)
# The registry kind: v1's nova-registry.json, byte for byte, where v2 reads it.
add_executable(app_migration_importer_registry_test importer_registry_test.cpp)
target_link_libraries(app_migration_importer_registry_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_registry_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_registry_test)
add_test(NAME app_migration_importer_registry_test COMMAND app_migration_importer_registry_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_registry_test)
set_tests_properties(app_migration_importer_registry_test PROPERTIES LABELS unit TIMEOUT 60)

# What the import leaves behind, by name. The rules v1.0.80 packages are this tree's own policy/rules, which v2 does not change;
# whoever takes v1's sources out of the tree keeps a copy of them for this test.
add_executable(app_migration_importer_left_behind_test importer_left_behind_test.cpp)
target_link_libraries(app_migration_importer_left_behind_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_left_behind_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_left_behind_test)
add_test(NAME app_migration_importer_left_behind_test
         COMMAND app_migration_importer_left_behind_test ${CMAKE_CURRENT_SOURCE_DIR}/../../../policy/rules
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_left_behind_test)
set_tests_properties(app_migration_importer_left_behind_test PROPERTIES LABELS unit TIMEOUT 60)

# The identities kind: the profile v1's drivers names, wherever it is, and who is left without a definition.
add_executable(app_migration_importer_identities_test importer_identities_test.cpp)
target_link_libraries(app_migration_importer_identities_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_identities_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_identities_test)
add_test(NAME app_migration_importer_identities_test COMMAND app_migration_importer_identities_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_identities_test)
set_tests_properties(app_migration_importer_identities_test PROPERTIES LABELS unit TIMEOUT 60)

# The secrets kind: v1's own stores into the vault; no value or key anywhere else, freed memory included.
add_executable(app_migration_importer_secrets_test importer_secrets_test.cpp)
target_link_libraries(app_migration_importer_secrets_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_secrets_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_secrets_test)
add_test(NAME app_migration_importer_secrets_test COMMAND app_migration_importer_secrets_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_secrets_test)
set_tests_properties(app_migration_importer_secrets_test PROPERTIES LABELS unit TIMEOUT 60)

# The fixtures are what v1.0.80's own code writes: its recorded output (v1_recorded/).
add_executable(app_migration_importer_recorded_test importer_recorded_test.cpp)
target_link_libraries(app_migration_importer_recorded_test PRIVATE nexus_app_migration_v1)
target_compile_options(app_migration_importer_recorded_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_recorded_test)
add_test(NAME app_migration_importer_recorded_test
         COMMAND app_migration_importer_recorded_test ${CMAKE_CURRENT_SOURCE_DIR}/v1_recorded
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_recorded_test)
set_tests_properties(app_migration_importer_recorded_test PROPERTIES LABELS unit TIMEOUT 60)

# A server directory v1.0.80's own code wrote (v1_recorded/hub), with every message held to what was sent.
add_executable(app_migration_importer_v1_hub_test importer_v1_hub_test.cpp)
target_link_libraries(app_migration_importer_v1_hub_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_v1_hub_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_v1_hub_test)
add_test(NAME app_migration_importer_v1_hub_test
         COMMAND app_migration_importer_v1_hub_test ${CMAKE_CURRENT_SOURCE_DIR}/v1_recorded
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_v1_hub_test)
set_tests_properties(app_migration_importer_v1_hub_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_migration_importer_walk importer_walk.cpp)
target_link_libraries(app_migration_importer_walk PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_walk PRIVATE ${app_migration_warnings})
# The walk on its own, outside TLC: it must run and write its records (the model checks need java).
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_walk)
add_test(NAME app_migration_importer_walk
         COMMAND app_migration_importer_walk 7 200 ${run_dir}/app_migration_importer_walk/V1ImportTraceData.tla
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_walk)
set_tests_properties(app_migration_importer_walk PROPERTIES LABELS unit TIMEOUT 60)

# Row 5.3: the gate that releases what the import held back, once v1 is confirmed stopped.
add_executable(app_migration_importer_gate_test importer_gate_test.cpp)
target_link_libraries(app_migration_importer_gate_test PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_gate_test PRIVATE ${app_migration_warnings})
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_gate_test)
add_test(NAME app_migration_importer_gate_test COMMAND app_migration_importer_gate_test
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_gate_test)
set_tests_properties(app_migration_importer_gate_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_migration_importer_gate_walk importer_gate_walk.cpp)
target_link_libraries(app_migration_importer_gate_walk PRIVATE nexus_app_importer)
target_compile_options(app_migration_importer_gate_walk PRIVATE ${app_migration_warnings})
# The walk on its own, outside TLC: it must run and write its records (the model checks need java).
file(MAKE_DIRECTORY ${run_dir}/app_migration_importer_gate_walk)
add_test(NAME app_migration_importer_gate_walk
         COMMAND app_migration_importer_gate_walk 7 120 ${run_dir}/app_migration_importer_gate_walk/V1GateTraceData.tla
         WORKING_DIRECTORY ${run_dir}/app_migration_importer_gate_walk)
set_tests_properties(app_migration_importer_gate_walk PROPERTIES LABELS unit TIMEOUT 60)

set(importer_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_kinds.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_roster.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_build.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_house.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_v1_state.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_v1_state.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_sessions.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_v2_bus.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_v2_bus.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_bus_messages.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_board.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_timers.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_dashboards.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_duty.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_ended_work.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_own_work.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_credits.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_session_facts.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_ui_layer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_window.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_server_files.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_driver_launch.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_tool_grants.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_reserve.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_homes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_memory.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_registry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_left_behind.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_domain.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_domain.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_secrets.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_identities.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_gate.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../importer_gate.cpp
    # and the v1 readers it links (nexus_app_migration_v1)
    ${CMAKE_CURRENT_SOURCE_DIR}/../v1_types.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../v1_json.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../v1_json.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../v1_parsers.h
    ${CMAKE_CURRENT_SOURCE_DIR}/../v1_parsers.cpp)
string(REPLACE ";" "|" importer_sources_arg "${importer_sources}")
add_test(NAME app_migration_importer_no_units
         COMMAND ${CMAKE_COMMAND} "-DSOURCES=${importer_sources_arg}" -P ${CMAKE_CURRENT_SOURCE_DIR}/importer_no_units.cmake)
set_tests_properties(app_migration_importer_no_units PROPERTIES LABELS check TIMEOUT 30)
string(REPLACE ";" "|" importer_planted_cmd
       "${CMAKE_COMMAND};-DSOURCES=${CMAKE_CURRENT_SOURCE_DIR}/importer_no_units_planted.txt;-P;${CMAKE_CURRENT_SOURCE_DIR}/importer_no_units.cmake")
# expect_refusal.cmake turns "|" back into the argument list, so the planted run names one source.
add_test(NAME app_migration_importer_no_units_planted
         COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${importer_planted_cmd}" "-DEXPECT=matches launchctl" -P ${mig_expect_script})
set_tests_properties(app_migration_importer_no_units_planted PROPERTIES LABELS check TIMEOUT 30)
# Roadmap row 5.5: the test fault seam is in the test library and never in the shipped one.
add_test(NAME app_migration_no_test_seam_shipped
         COMMAND ${CMAKE_COMMAND} -DSHIPPED=$<TARGET_FILE:nexus_app_migration>
                 -DSEAMED=$<TARGET_FILE:nexus_app_migration_cutover_on>
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/no_test_seam_shipped.cmake)
set_tests_properties(app_migration_no_test_seam_shipped PROPERTIES LABELS check TIMEOUT 30)

# Planted: a fault switch named in a target built like the shipped library refuses to compile.
add_library(app_migration_test_seam_planted_obj OBJECT EXCLUDE_FROM_ALL planted_test_seam.cpp)
target_link_libraries(app_migration_test_seam_planted_obj PRIVATE nexus_app_migration)
target_compile_options(app_migration_test_seam_planted_obj PRIVATE ${app_migration_warnings})
# Planted: the shipped library's own source, given the seam, refuses to compile.
add_library(app_migration_shipped_seam_planted_obj OBJECT EXCLUDE_FROM_ALL ../handover.cpp)
target_include_directories(app_migration_shipped_seam_planted_obj PRIVATE ${PROJECT_SOURCE_DIR}/..)
target_link_libraries(app_migration_shipped_seam_planted_obj PRIVATE nexus_app_migration_cutover_on)
target_compile_definitions(app_migration_shipped_seam_planted_obj PRIVATE NEXUS_MIGRATION_SHIPPED=1)
target_compile_options(app_migration_shipped_seam_planted_obj PRIVATE ${app_migration_warnings})
string(REPLACE ";" "|" mig_seam_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_migration_test_seam_planted_obj;${mig_planted_config_arg}")
string(REPLACE ";" "|" mig_shipped_seam_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_migration_shipped_seam_planted_obj;${mig_planted_config_arg}")
add_test(NAME app_migration_test_seam_planted
         COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${mig_seam_cmd}" "-DEXPECT=is for test targets only" -P ${mig_expect_script})
add_test(NAME app_migration_shipped_seam_planted
         COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${mig_shipped_seam_cmd}"
                 "-DEXPECT=the shipped migration library is built with the test fault seam" -P ${mig_expect_script})
set_tests_properties(app_migration_test_seam_planted app_migration_shipped_seam_planted PROPERTIES
                     LABELS check TIMEOUT 120 RESOURCE_LOCK nexus_build_dir)

add_executable(app_migration_tab_layout_test tab_layout_test.cpp)
target_link_libraries(app_migration_tab_layout_test PRIVATE nexus_app_migration_v1)
target_compile_options(app_migration_tab_layout_test PRIVATE ${app_migration_warnings})
add_test(NAME app_migration_tab_layout_test COMMAND app_migration_tab_layout_test)
set_tests_properties(app_migration_tab_layout_test PROPERTIES LABELS unit TIMEOUT 10)
