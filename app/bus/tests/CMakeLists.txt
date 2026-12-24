add_executable(app_bus_test bus_test.cpp)
target_link_libraries(app_bus_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_test COMMAND app_bus_test)
set_tests_properties(app_bus_test PROPERTIES LABELS unit)

# Swap row 3.1: a message is found by its id with one record read (a counting backend, 100,000 messages kept).
add_executable(app_bus_find_by_id_test find_by_id_test.cpp)
target_link_libraries(app_bus_find_by_id_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_find_by_id_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_find_by_id_test COMMAND app_bus_find_by_id_test)
set_tests_properties(app_bus_find_by_id_test PROPERTIES LABELS unit TIMEOUT 120)

# Swap row 3.1: what the bus forgets, case by case (app/bus/prune.h).
add_executable(app_bus_prune_test prune_test.cpp)
target_link_libraries(app_bus_prune_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_prune_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_prune_test COMMAND app_bus_prune_test)
set_tests_properties(app_bus_prune_test PROPERTIES LABELS unit TIMEOUT 60)

# Swap row 3.1: the prune walked for app/bus/models/AppBusPrune.tla (through AppBusPruneTrace.tla).
add_executable(app_bus_prune_walk prune_walk.cpp walk.h)
target_link_libraries(app_bus_prune_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_prune_walk PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_prune_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Swap row 3.1: the records in memory walked for app/bus/models/AppBusKept.tla (through AppBusKeptTrace.tla).
add_executable(app_bus_kept_walk kept_walk.cpp)
target_link_libraries(app_bus_kept_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_kept_walk PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_kept_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Swap row 3.1: an idle bus writes nothing (store writes counted across 1,000 idle ticks, time an argument).
add_executable(app_bus_idle_writes_test idle_writes_test.cpp)
target_link_libraries(app_bus_idle_writes_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_idle_writes_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_idle_writes_test COMMAND app_bus_idle_writes_test)
set_tests_properties(app_bus_idle_writes_test PROPERTIES LABELS unit TIMEOUT 60)

# What a message costs the store is the same after 1,000 as at first.
add_executable(app_bus_send_bytes_test send_bytes_test.cpp)
target_link_libraries(app_bus_send_bytes_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_send_bytes_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_send_bytes_test COMMAND app_bus_send_bytes_test)
set_tests_properties(app_bus_send_bytes_test PROPERTIES LABELS unit TIMEOUT 60)

# What a pass and a send cost with much mail waiting; it fails when a quiet pass writes.
add_executable(app_bus_kept_cost_bench kept_cost_bench.cpp)
target_link_libraries(app_bus_kept_cost_bench PRIVATE nexus_app_bus)
target_compile_definitions(app_bus_kept_cost_bench PRIVATE NEXUS_BUS_REFUSES_NOW)
target_compile_options(app_bus_kept_cost_bench PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_kept_cost_bench COMMAND app_bus_kept_cost_bench 500 1000)
set_tests_properties(app_bus_kept_cost_bench PROPERTIES LABELS bench TIMEOUT 60)

# Swap row 3.1: an operation decodes only what it needs and encodes only what it changes (10,000 notes present).
add_executable(app_bus_touch_test touch_test.cpp)
target_link_libraries(app_bus_touch_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_touch_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_touch_test COMMAND app_bus_touch_test)
set_tests_properties(app_bus_touch_test PROPERTIES LABELS unit TIMEOUT 120)

add_executable(app_bus_walk bus_walk.cpp walk.h)
target_link_libraries(app_bus_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_walk PRIVATE ${app_bus_warnings})

add_executable(app_bus_fuzz_corpus_test fuzz_corpus_test.cpp)
target_link_libraries(app_bus_fuzz_corpus_test PRIVATE nexus_app_bus)
target_include_directories(app_bus_fuzz_corpus_test PRIVATE ${PROJECT_SOURCE_DIR}/fuzz)
target_compile_definitions(app_bus_fuzz_corpus_test PRIVATE NEXUS_BUS_FUZZ_CORPUS_DIR="${PROJECT_SOURCE_DIR}/tests/fuzz_corpus")
if(MSVC)
    target_compile_definitions(app_bus_fuzz_corpus_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
target_compile_options(app_bus_fuzz_corpus_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_fuzz_corpus_test COMMAND app_bus_fuzz_corpus_test)
set_tests_properties(app_bus_fuzz_corpus_test PROPERTIES LABELS check TIMEOUT 30)
# Fable H17: the linear scan_prefix and scan_pem_keys find exactly what the old quadratic ones did, on seeded
# adversarial texts (unit: fixed seed, no clock).
add_executable(app_bus_scanner_diff_test scanner_diff_test.cpp)
target_link_libraries(app_bus_scanner_diff_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_scanner_diff_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_scanner_diff_test COMMAND app_bus_scanner_diff_test)
set_tests_properties(app_bus_scanner_diff_test PROPERTIES LABELS unit TIMEOUT 60)
# Fable H17: the secret scan of a 1 MiB body built to defeat it ends in its length, not its square. The ctest
# TIMEOUT is the bound (before the fix each flood took minutes), so it is functional.
add_executable(app_bus_scanner_flood_test scanner_flood_test.cpp)
target_link_libraries(app_bus_scanner_flood_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_scanner_flood_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_scanner_flood_test COMMAND app_bus_scanner_flood_test)
set_tests_properties(app_bus_scanner_flood_test PROPERTIES LABELS functional TIMEOUT 60)
if(MSVC)
    target_compile_definitions(app_bus_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(app_bus_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_library(app_bus_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(app_bus_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_bus_nodiscard_planted_obj PRIVATE ${app_bus_warnings})
target_compile_features(app_bus_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(app_bus_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(app_bus_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_bus_switch_enum_planted_obj PRIVATE ${app_bus_warnings})
target_compile_features(app_bus_switch_enum_planted_obj PRIVATE cxx_std_17)

set(bus_expect_script ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
set(bus_planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(bus_planted_config_arg --config $<CONFIG>)
endif()
set(bus_expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(bus_expect_switch_msg "C4061")
endif()
string(REPLACE ";" "|" bus_nd_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_bus_nodiscard_planted_obj;${bus_planted_config_arg}")
string(REPLACE ";" "|" bus_sw_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_bus_switch_enum_planted_obj;${bus_planted_config_arg}")
add_test(NAME app_bus_nodiscard_planted COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${bus_nd_cmd}" "-DEXPECT=nodiscard" -P ${bus_expect_script})
add_test(NAME app_bus_switch_enum_planted COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${bus_sw_cmd}" "-DEXPECT=${bus_expect_switch_msg}" -P ${bus_expect_script})
# One lock for every test that builds inside the build directory: core/tests/CMakeLists.txt says why.
set_tests_properties(app_bus_nodiscard_planted app_bus_switch_enum_planted
    PROPERTIES LABELS check RESOURCE_LOCK nexus_build_dir)

# Timed messages ported from v1 (docs/notes.md, Wakes and Timers): wakes and timers as turns of a mock driver.
add_executable(app_bus_timers_test timers_test.cpp)
target_link_libraries(app_bus_timers_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_timers_test PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_timers_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME app_bus_timers_test COMMAND app_bus_timers_test)
set_tests_properties(app_bus_timers_test PROPERTIES LABELS unit TIMEOUT 30)

# v2's timers walked for v1's model, models/RepeatWakes.tla through models/RepeatWakesTrace.tla (app/bus/models).
add_executable(app_bus_repeat_wakes_walk repeat_wakes_walk.cpp walk.h)
target_link_libraries(app_bus_repeat_wakes_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_repeat_wakes_walk PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_repeat_wakes_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Audit 06 L3: delivery order is the committed sequence, never the wall clock (time an argument).
add_executable(app_bus_order_test order_test.cpp)
target_link_libraries(app_bus_order_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_order_test PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_order_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME app_bus_order_test COMMAND app_bus_order_test)
set_tests_properties(app_bus_order_test PROPERTIES LABELS unit TIMEOUT 60)

# The bridge to the outside message bus (bridge.h, models/BusBridge.tla): its unit tests, and the walk that binds it
# to its model (models/CMakeLists.txt).
add_executable(app_bus_bridge_test bridge_test.cpp)
target_link_libraries(app_bus_bridge_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_bridge_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_bridge_test COMMAND app_bus_bridge_test)
set_tests_properties(app_bus_bridge_test PROPERTIES LABELS unit TIMEOUT 30)

# The transport's half that runs nothing (nova_bus.h): v1's nova-bus send command and its sorting of the result.
add_executable(app_bus_nova_bus_test nova_bus_test.cpp)
target_link_libraries(app_bus_nova_bus_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_nova_bus_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_nova_bus_test COMMAND app_bus_nova_bus_test)
set_tests_properties(app_bus_nova_bus_test PROPERTIES LABELS unit TIMEOUT 30)

add_executable(app_bus_bridge_walk bridge_walk.cpp walk.h)
target_link_libraries(app_bus_bridge_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_bridge_walk PRIVATE ${app_bus_warnings})
# The inbound side's half that runs nothing (hook_frame.h, bus_hooks.h): the hook's command, the delivery decoder and
# the per-inbox supervisor, and the walk that binds the supervisor to models/BusHooks.tla (models/CMakeLists.txt).
add_executable(app_bus_hooks_test bus_hooks_test.cpp)
target_link_libraries(app_bus_hooks_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_hooks_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_hooks_test COMMAND app_bus_hooks_test)
set_tests_properties(app_bus_hooks_test PROPERTIES LABELS unit TIMEOUT 30)

add_executable(app_bus_hooks_walk bus_hooks_walk.cpp walk.h)
target_link_libraries(app_bus_hooks_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_hooks_walk PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_hooks_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(app_bus_hooks_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(app_bus_bridge_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(app_bus_bridge_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Each AI's outside bus address and the sender wait from the registry's roster (bus_grants.h, models/BusGrants.tla,
# row 6.1 part 3c): its unit tests, and the walk that binds it to its model (models/CMakeLists.txt).
add_executable(app_bus_bus_grants_test bus_grants_test.cpp)
target_link_libraries(app_bus_bus_grants_test PRIVATE nexus_app_bus)
target_compile_options(app_bus_bus_grants_test PRIVATE ${app_bus_warnings})
add_test(NAME app_bus_bus_grants_test COMMAND app_bus_bus_grants_test)
set_tests_properties(app_bus_bus_grants_test PROPERTIES LABELS unit TIMEOUT 30)

add_executable(app_bus_bus_grants_walk bus_grants_walk.cpp walk.h)
target_link_libraries(app_bus_bus_grants_walk PRIVATE nexus_app_bus)
target_compile_options(app_bus_bus_grants_walk PRIVATE ${app_bus_warnings})
if(MSVC)
    target_compile_definitions(app_bus_bus_grants_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_definitions(app_bus_bus_grants_walk PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
