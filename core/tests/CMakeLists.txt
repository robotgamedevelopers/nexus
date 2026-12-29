# Core's tests. Unit tests (label unit): no real time, no sockets, no processes, no outside service; each in a working
# directory of its own under the build tree. Functional tests (label functional): real processes, local sockets and
# named pipes (never the network), and a little real time. The checks' own tests (label check): each build check
# refuses what it must, as planted. Each test program fails when it ran no check at all.

# The tests use the C library's plain calls (fopen, getenv); MSVC's deprecation of them is for core's own code.
if(MSVC)
    set(test_definitions _CRT_SECURE_NO_WARNINGS)
endif()

function(core_test name source label)
    set(lib nexus_core_boot)
    if(ARGC GREATER 3)
        set(lib ${ARGV3})
    endif()
    add_executable(${name} ${source})
    target_compile_definitions(${name} PRIVATE ${test_definitions})
    target_link_libraries(${name} PRIVATE nexus_core_boot nexus_core_record nexus_core_link nexus_core_supervisor ${lib})
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${core_warnings})
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/${name})
    file(MAKE_DIRECTORY ${dir})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${dir})
    set_tests_properties(${name} PROPERTIES LABELS ${label} TIMEOUT 60)
endfunction()

core_test(core_durable_test durable_test.cpp unit)
core_test(core_lock_test lock_test.cpp unit)
core_test(core_handoff_test handoff_test.cpp unit)
core_test(core_crypto_test crypto_test.cpp unit)
core_test(core_process_test process_test.cpp functional)
core_test(core_process_group_test process_group_test.cpp unit)
core_test(core_local_test local_test.cpp functional)
core_test(core_platform_torture_test platform_torture_test.cpp functional)
core_test(core_boot_test boot_test.cpp unit)
core_test(core_launch_test launch_test.cpp functional)
core_test(core_record_test record_test.cpp unit nexus_core_record)
target_include_directories(core_record_test PRIVATE ${PROJECT_SOURCE_DIR}/gen ${CMAKE_CURRENT_SOURCE_DIR}/record_next/gen)
core_test(core_link_test link_test.cpp functional nexus_core_link)
core_test(core_link_epoch_test link_epoch_test.cpp unit nexus_core_link)
core_test(core_held_test held_test.cpp functional nexus_core_held)
core_test(core_supervisor_test supervisor_test.cpp unit nexus_core_supervisor)
core_test(core_trust_root_test trust_root_test.cpp unit nexus_core_supervisor)
core_test(core_window_module_package_test window_module_package_test.cpp unit nexus_core_supervisor)
core_test(core_supervisor_functional_test supervisor_functional_test.cpp functional nexus_core_supervisor)
core_test(core_survival_test survival_test.cpp functional nexus_core_supervisor)
core_test(core_window_test window_test.cpp functional nexus_core_window)
target_link_libraries(core_window_test PRIVATE Threads::Threads)
# The window host's one scratch buffer (window/shared_scratch.h): its holder rule, bound, and a two-thread race that
# must see both orders; and core's peak memory with every external-surface slot in use. Linux only: its one user is
# window/linux.cpp, so elsewhere these would test code no build ships (and lengthen the 2-minute Windows legs).
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    core_test(core_window_scratch_test window_scratch_test.cpp unit nexus_core_window)
    target_link_libraries(core_window_scratch_test PRIVATE Threads::Threads)
    core_test(core_window_scratch_peak window_scratch_peak.cpp functional nexus_core_window)
endif()
core_test(core_win32_text_input_test win32_text_input_test.cpp unit nexus_core_window)
core_test(core_overlay_test overlay_test.cpp unit nexus_core_window)
core_test(core_frame_pacer_test frame_pacer_test.cpp unit nexus_core_window)
if(APPLE AND NOT IOS)
    core_test(core_apple_pointer_test apple_pointer_test.mm unit nexus_core_window)
    core_test(core_apple_text_input_test apple_text_input_test.mm unit nexus_core_window)
    core_test(core_apple_clipboard_test apple_clipboard_test.mm unit nexus_core_window)
    set_source_files_properties(apple_pointer_test.mm apple_text_input_test.mm apple_clipboard_test.mm
        PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(core_apple_pointer_test core_apple_text_input_test core_apple_clipboard_test
        PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
    # By hand on a Mac nobody is at (it opens a window): not a test of ctest's.
    add_executable(core_apple_frame_rate_bench apple_frame_rate_bench.mm)
    set_source_files_properties(apple_frame_rate_bench.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(core_apple_frame_rate_bench PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
    target_link_libraries(core_apple_frame_rate_bench PRIVATE nexus_core_window)
    target_include_directories(core_apple_frame_rate_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_apple_frame_rate_bench PRIVATE ${core_warnings})
    # The macOS overlay on the window server. Always built, and registered with no ctest: the Macs that run v2's jobs
    # are a person's own (display_guard.h). It is run by hand on a fleet Mac: NEXUS_TEST_DISPLAY=1
    # core_apple_overlay_test, then core_apple_overlay_test --screen.
    add_executable(core_apple_overlay_test apple_overlay_test.mm)
    target_link_libraries(core_apple_overlay_test PRIVATE nexus_core_window)
    target_include_directories(core_apple_overlay_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_apple_overlay_test PRIVATE ${core_warnings})
    set_source_files_properties(apple_overlay_test.mm PROPERTIES LANGUAGE OBJCXX COMPILE_OPTIONS "-fobjc-arc")
    set_target_properties(core_apple_overlay_test PROPERTIES OBJCXX_STANDARD 17 OBJCXX_STANDARD_REQUIRED ON)
endif()
core_test(core_rescue_test rescue_test.cpp unit nexus_core_rescue)
core_test(core_daemon_test daemon_test.cpp unit nexus_core_daemon)
# Swap row 3.10 (t-sp-upgrade-keeps): a queued swap is given up, not asked again for ever, when the server withdraws
# its drain or has refused it past v1.0.80's handover wait. Two cases of one program, chosen by its argument.
add_executable(core_daemon_drain_test daemon_drain_test.cpp)
target_compile_definitions(core_daemon_drain_test PRIVATE ${test_definitions})
target_link_libraries(core_daemon_drain_test PRIVATE nexus_core_boot nexus_core_record nexus_core_link
                      nexus_core_supervisor nexus_core_daemon)
target_include_directories(core_daemon_drain_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_daemon_drain_test PRIVATE ${core_warnings})
foreach(drain_case IN ITEMS withdrawn refused-wait window-holds)
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/core_daemon_drain_${drain_case})
    file(MAKE_DIRECTORY ${dir})
    add_test(NAME core_daemon_drain_${drain_case} COMMAND core_daemon_drain_test ${drain_case} WORKING_DIRECTORY ${dir})
    set_tests_properties(core_daemon_drain_${drain_case} PROPERTIES LABELS unit TIMEOUT 60
                         FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
endforeach()
unset(drain_case)
unset(dir)
core_test(core_fs_torture_test fs_torture_test.cpp functional nexus_core_supervisor)
set_tests_properties(core_fs_torture_test PROPERTIES TIMEOUT 180)
core_test(core_chaos_process_test chaos_process_test.cpp functional)
set_tests_properties(core_chaos_process_test PROPERTIES TIMEOUT 300)
add_executable(core_chaos_network_test chaos_network_test.cpp)
target_compile_definitions(core_chaos_network_test PRIVATE ${test_definitions})
target_link_libraries(core_chaos_network_test PRIVATE nexus_core_boot nexus_core_record nexus_core_link nexus_core_supervisor)
target_include_directories(core_chaos_network_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_chaos_network_test PRIVATE ${core_warnings})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_chaos_network_test)
add_test(NAME core_chaos_network_test COMMAND core_chaos_network_test --quick
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_chaos_network_test)
# Each socket binds to an OS-assigned loopback port, including every client rebind.
set_tests_properties(core_chaos_network_test PROPERTIES LABELS functional TIMEOUT 90)
# The full-duplex, interface, concurrent AEAD, and loopback tests use threads.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(core_local_test PRIVATE Threads::Threads)

add_executable(core_all_layers_integration_test all_layers_integration_test.cpp)
target_compile_definitions(core_all_layers_integration_test PRIVATE ${test_definitions} NEXUS_CORE_BIN="$<TARGET_FILE:nexus_core>")
add_dependencies(core_all_layers_integration_test nexus_core)
target_link_libraries(core_all_layers_integration_test PRIVATE nexus_core_crypto nexus_core_boot nexus_core_record nexus_core_link nexus_core_held nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue Threads::Threads)
target_include_directories(core_all_layers_integration_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_all_layers_integration_test PRIVATE ${core_warnings})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_all_layers_integration_test)
add_test(NAME core_all_layers_integration_test COMMAND core_all_layers_integration_test
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_all_layers_integration_test)
# TIMEOUT: over the 60 s the test gives `core run` to mark its build good (boot::LaunchOptions::deadline_ms), so a
# late mark fails at its own check, with what it saw, before ctest stops the test.
set_tests_properties(core_all_layers_integration_test PROPERTIES LABELS functional TIMEOUT 120)

# The real daemon, `core run`, as the launcher starts it (core/supervisor/daemon.h), with the stub application, a
# broken one, and a hung one (the stub built to stop answering once ready; for these tests only).
if(NOT IOS)
    add_library(core_test_hang_module SHARED ${PROJECT_SOURCE_DIR}/cmake/application_stub.cpp)
    target_compile_definitions(core_test_hang_module PRIVATE NEXUS_STUB_HANG_AFTER_READY=1)
    target_link_libraries(core_test_hang_module PRIVATE nexus_core_interface)
    target_compile_options(core_test_hang_module PRIVATE ${core_warnings})
    set_target_properties(core_test_hang_module PROPERTIES PREFIX "" OUTPUT_NAME "application_hang")
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_core_sign_program(core_test_hang_module)
    endif()
    add_library(core_test_slow_end_module SHARED ${PROJECT_SOURCE_DIR}/cmake/application_stub.cpp)
    target_compile_definitions(core_test_slow_end_module PRIVATE NEXUS_STUB_SLOW_END_MS=3000)
    target_link_libraries(core_test_slow_end_module PRIVATE nexus_core_interface)
    target_compile_options(core_test_slow_end_module PRIVATE ${core_warnings})
    set_target_properties(core_test_slow_end_module PROPERTIES PREFIX "" OUTPUT_NAME "application_slow_end")
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_core_sign_program(core_test_slow_end_module)
    endif()
    add_library(core_test_stub_b_module SHARED ${PROJECT_SOURCE_DIR}/cmake/application_stub.cpp)
    target_compile_definitions(core_test_stub_b_module PRIVATE NEXUS_STUB_VARIANT="b")
    target_link_libraries(core_test_stub_b_module PRIVATE nexus_core_interface)
    target_compile_options(core_test_stub_b_module PRIVATE ${core_warnings})
    set_target_properties(core_test_stub_b_module PROPERTIES PREFIX "" OUTPUT_NAME "application_b")
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_core_sign_program(core_test_stub_b_module)
    endif()
    foreach(version day_a day_b)
        add_library(core_test_${version} SHARED update_day_module.cpp)
        target_compile_definitions(core_test_${version} PRIVATE NEXUS_STUB_VARIANT="${version}")
        target_link_libraries(core_test_${version} PRIVATE nexus_core_interface)
        target_compile_options(core_test_${version} PRIVATE ${core_warnings})
        if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            nexus_core_sign_program(core_test_${version})
        endif()
    endforeach()
    add_executable(core_daemon_functional_test daemon_functional_test.cpp)
    add_dependencies(core_daemon_functional_test core_test_day_a core_test_day_b)
    target_compile_definitions(core_daemon_functional_test PRIVATE
        DAY_A="$<TARGET_FILE:core_test_day_a>" DAY_B="$<TARGET_FILE:core_test_day_b>")
    target_compile_definitions(core_daemon_functional_test PRIVATE ${test_definitions}
        NEXUS_CORE_BIN="$<TARGET_FILE:nexus_core>"
        NEXUS_APP_MODULE_BIN="$<TARGET_FILE:nexus_application_module>"
        NEXUS_HANG_MODULE_BIN="$<TARGET_FILE:core_test_hang_module>"
        NEXUS_SLOW_END_MODULE_BIN="$<TARGET_FILE:core_test_slow_end_module>"
        NEXUS_STUB_B_MODULE_BIN="$<TARGET_FILE:core_test_stub_b_module>")
    target_link_libraries(core_daemon_functional_test PRIVATE nexus_core_daemon)
    target_include_directories(core_daemon_functional_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_daemon_functional_test PRIVATE ${core_warnings})
    add_dependencies(core_daemon_functional_test nexus_core nexus_application_module core_test_hang_module
                     core_test_stub_b_module core_test_slow_end_module)
    foreach(case broken healthy hung ordered_stop opening shell swap reset lifeline held_swap normal nohello silent dies slow)
        file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_daemon_functional_${case})
        add_test(NAME core_daemon_functional_${case} COMMAND core_daemon_functional_test ${case}
                 WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_daemon_functional_${case})
        set_tests_properties(core_daemon_functional_${case} PROPERTIES LABELS functional TIMEOUT 90)
    endforeach()
    # On Windows, process starts are slow enough that the cases which wait on a running daemon in real time do not
    # fit beside the rest in a per-commit job's 2 minutes: there they run in the nightly tier, with no time limit.
    if(WIN32)
        set_property(TEST core_daemon_functional_broken core_daemon_functional_healthy core_daemon_functional_hung
                     APPEND PROPERTY LABELS nightly)
    endif()
endif()

if(NOT IOS)
    add_executable(nexus_bad_core_v201 bad_core_v201.cpp)
    target_compile_options(nexus_bad_core_v201 PRIVATE ${core_warnings})
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        nexus_core_sign_program(nexus_bad_core_v201)
    endif()

    add_executable(packaging_cutover_test packaging_cutover_test.cpp)
    target_compile_definitions(packaging_cutover_test PRIVATE ${test_definitions}
        NEXUS_CORE_CLI_BIN="$<TARGET_FILE_DIR:nexus_core>/nexus-core${CMAKE_EXECUTABLE_SUFFIX}"
        NEXUS_APP_MODULE_BIN="$<TARGET_FILE:nexus_application_module>"
        NEXUS_BAD_CORE_V201_BIN="$<TARGET_FILE:nexus_bad_core_v201>")
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_compile_definitions(packaging_cutover_test PRIVATE NEXUS_APP_BUNDLE_DIR="$<TARGET_BUNDLE_DIR:nexus_app>")
        add_dependencies(packaging_cutover_test nexus_app)
    endif()
    add_dependencies(packaging_cutover_test nexus_core nexus_application_module nexus_bad_core_v201)
    target_link_libraries(packaging_cutover_test PRIVATE nexus_core_crypto nexus_core_boot nexus_core_record nexus_core_held nexus_core_interface nexus_core_supervisor Threads::Threads)
    target_include_directories(packaging_cutover_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(packaging_cutover_test PRIVATE ${core_warnings})
    file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/packaging_cutover_test)
    add_test(NAME packaging_cutover_test COMMAND packaging_cutover_test
             WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/packaging_cutover_test)
    # Not serial: each run installs into a root of its own under this directory (cutover-<pid>-<random>, held by a lock
    # beside it), with its own HOME, service file and control socket, and calls no launchctl or systemctl.
    set_tests_properties(packaging_cutover_test PROPERTIES LABELS functional TIMEOUT 90)
endif()

file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_probe_test)
add_test(NAME core_probe_test COMMAND nexus_core_probe WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_probe_test)
set_tests_properties(core_probe_test PROPERTIES LABELS functional TIMEOUT 60)
target_link_libraries(core_record_test PRIVATE Threads::Threads)
target_link_libraries(core_platform_torture_test PRIVATE Threads::Threads)
target_link_libraries(core_link_test PRIVATE Threads::Threads)
core_test(core_io_tsan_torture_test io_tsan_torture_test.cpp functional)
target_link_libraries(core_io_tsan_torture_test PRIVATE nexus_core_held nexus_core_interface Threads::Threads)
target_link_libraries(core_chaos_process_test PRIVATE nexus_core_interface Threads::Threads)
target_link_libraries(core_chaos_network_test PRIVATE Threads::Threads)

core_test(core_dst_torture dst_torture_test.cpp functional)
set_tests_properties(core_dst_torture PROPERTIES TIMEOUT 240)
target_include_directories(core_dst_torture PRIVATE ${PROJECT_SOURCE_DIR}/gen)
target_link_libraries(core_dst_torture PRIVATE Threads::Threads)

add_library(core_bearssl_abi_check STATIC bearssl_abi_check.c)
target_include_directories(core_bearssl_abi_check PRIVATE
    ${PROJECT_SOURCE_DIR}/vendor/bearssl/inc
    ${PROJECT_SOURCE_DIR}/vendor/bearssl/src)
target_compile_definitions(core_bearssl_abi_check PRIVATE BR_LE_UNALIGNED=0 BR_BE_UNALIGNED=0)
if(MSVC)
    target_compile_options(core_bearssl_abi_check PRIVATE /W2)
else()
    target_compile_options(core_bearssl_abi_check PRIVATE -Wall -Wextra)
endif()
target_link_libraries(core_bearssl_abi_check PRIVATE nexus_core_bearssl)
target_link_libraries(core_crypto_test PRIVATE nexus_core_crypto core_bearssl_abi_check Threads::Threads)

add_executable(core_interface_test interface_test.cpp)
target_compile_definitions(core_interface_test PRIVATE ${test_definitions})
target_link_libraries(core_interface_test PRIVATE nexus_core_interface Threads::Threads)
target_include_directories(core_interface_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_interface_test PRIVATE ${core_warnings})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
add_test(NAME core_interface_unit_test COMMAND core_interface_test unit
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
add_test(NAME core_interface_test COMMAND core_interface_test functional
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
set_tests_properties(core_interface_unit_test PROPERTIES LABELS unit TIMEOUT 60)
set_tests_properties(core_interface_test PROPERTIES LABELS functional TIMEOUT 60)

add_executable(core_load_bench load_bench.cpp)
target_compile_definitions(core_load_bench PRIVATE ${test_definitions})
target_link_libraries(core_load_bench PRIVATE nexus_core_boot nexus_core_record nexus_core_crypto nexus_core_link nexus_core_held nexus_core_interface Threads::Threads)
target_include_directories(core_load_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_load_bench PRIVATE ${core_warnings})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_load_bench)
add_test(NAME core_load_bench_quick COMMAND core_load_bench --quick
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_load_bench)
set_tests_properties(core_load_bench_quick PROPERTIES LABELS functional TIMEOUT 60)
set_tests_properties(core_chaos_network_test core_fs_torture_test core_load_bench_quick core_dst_torture core_chaos_process_test core_all_layers_integration_test PROPERTIES COST 100)
# The nightly tier: the torture, chaos and load runs (caps of 60 to 300 s, each longer than a 2-minute per-commit job)
# and the packaging cutover carry label nightly. Per-commit CI runs ctest -LE '^nightly$'; the nightly (v2-nightly.yml)
# runs them with no time limit (NEXUS_TLC_UNCAPPED below).
set_property(TEST core_fs_torture_test core_chaos_process_test core_chaos_network_test core_dst_torture core_load_bench_quick
             APPEND PROPERTY LABELS nightly)
if(TEST packaging_cutover_test)
    set_property(TEST packaging_cutover_test APPEND PROPERTY LABELS nightly)
endif()

core_test(core_fuzz_corpus_test fuzz_corpus_test.cpp functional)
target_include_directories(core_fuzz_corpus_test PRIVATE ${PROJECT_SOURCE_DIR}/fuzz)
target_compile_definitions(core_fuzz_corpus_test PRIVATE NEXUS_FUZZ_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz_corpus")

# No write of the platform's that is given a time waits longer, whoever does not read. It says too what this system does with
# a bare MSG_DONTWAIT.
if(NOT WIN32)
    add_executable(core_write_wait_test write_wait_test.cpp)
    target_link_libraries(core_write_wait_test PRIVATE nexus_core_platform)
    target_include_directories(core_write_wait_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_write_wait_test PRIVATE ${core_warnings})
    add_test(NAME core_write_wait_test COMMAND core_write_wait_test)
    set_tests_properties(core_write_wait_test PROPERTIES LABELS functional TIMEOUT 60)
endif()

# Core between an application's two sides (supervisor/peer.cpp): neither waits for the other. The test is its own application.
if(NOT WIN32)
    add_executable(core_peer_test peer_test.cpp)
    target_link_libraries(core_peer_test PRIVATE nexus_core_boot nexus_core_held nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue nexus_core_daemon)
    target_include_directories(core_peer_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_peer_test PRIVATE ${core_warnings})
    add_test(NAME core_peer_test COMMAND core_peer_test)
    set_tests_properties(core_peer_test PROPERTIES LABELS functional TIMEOUT 120)
endif()

# The model walks (core/models runs them).
foreach(walk lock_walk durable_walk reap_walk boot_walk record_walk link_walk link_epoch_walk held_walk interface_walk supervisor_walk window_walk overlay_walk overlay_launch_walk ordered_stop_walk rescue_walk handoff_walk frame_pacer_walk)
    add_executable(core_${walk} ${walk}.cpp)
    target_compile_definitions(core_${walk} PRIVATE ${test_definitions})
    target_link_libraries(core_${walk} PRIVATE nexus_core_boot nexus_core_record nexus_core_link nexus_core_held nexus_core_interface nexus_core_supervisor nexus_core_window nexus_core_rescue nexus_core_daemon)
    target_include_directories(core_${walk} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/record_next/gen)
    target_compile_options(core_${walk} PRIVATE ${core_warnings})
endforeach()
# The shared scratch's walk (WindowScratchTrace.tla), Linux only like the scratch's user, window/linux.cpp.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(core_window_scratch_walk window_scratch_walk.cpp)
    target_compile_definitions(core_window_scratch_walk PRIVATE ${test_definitions})
    target_link_libraries(core_window_scratch_walk PRIVATE nexus_core_window)
    target_include_directories(core_window_scratch_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_window_scratch_walk PRIVATE ${core_warnings})
endif()
# The link walks again on link code with one fault planted (session.cpp), each its own copy of the link library
# (nexus_core_link is untouched); the trace check named must go red on it (core/models/CMakeLists.txt):
#   core_link_walk_mut_replay         NEXUS_CORE_FAULT_ACCEPT_REPLAY  core_tlc_connection_trace_mut_replay
#   core_link_epoch_walk_mut_noepoch  NEXUS_CORE_FAULT_NO_EPOCH       core_tlc_link_epoch_trace_mut_noepoch
#   core_link_epoch_walk_mut_nofloor  NEXUS_CORE_FAULT_NO_FLOOR       core_tlc_link_epoch_trace_mut_nofloor
#   core_link_epoch_walk_mut_nonudge  NEXUS_CORE_FAULT_NO_NUDGE       core_tlc_link_epoch_trace_mut_nonudge
#   core_link_epoch_walk_mut_oldopen  (session.cpp rewritten, below)  core_tlc_link_epoch_trace_mut_oldopen
if(NEXUS_CORE_MODELS)
    function(core_link_mutant walk mut define)
        add_library(core_link_mut_${mut} STATIC ${PROJECT_SOURCE_DIR}/link/socket.cpp ${PROJECT_SOURCE_DIR}/link/bootstrap.cpp
                    ${PROJECT_SOURCE_DIR}/link/codec.cpp ${PROJECT_SOURCE_DIR}/link/session.cpp)
        target_compile_definitions(core_link_mut_${mut} PRIVATE ${define})
        target_include_directories(core_link_mut_${mut} PUBLIC ${PROJECT_SOURCE_DIR})
        target_link_libraries(core_link_mut_${mut} PUBLIC nexus_core_platform nexus_core_crypto $<$<BOOL:${WIN32}>:ws2_32>)
        target_compile_options(core_link_mut_${mut} PRIVATE ${core_warnings})
        add_executable(core_${walk}_mut_${mut} ${walk}.cpp)
        target_compile_definitions(core_${walk}_mut_${mut} PRIVATE ${test_definitions})
        target_link_libraries(core_${walk}_mut_${mut} PRIVATE core_link_mut_${mut})
        target_include_directories(core_${walk}_mut_${mut} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_compile_options(core_${walk}_mut_${mut} PRIVATE ${core_warnings})
    endfunction()
    core_link_mutant(link_walk replay NEXUS_CORE_FAULT_ACCEPT_REPLAY)
    core_link_mutant(link_epoch_walk noepoch NEXUS_CORE_FAULT_NO_EPOCH)
    core_link_mutant(link_epoch_walk nofloor NEXUS_CORE_FAULT_NO_FLOOR)
    core_link_mutant(link_epoch_walk nonudge NEXUS_CORE_FAULT_NO_NUDGE)
    # The open before a2a74d3c: a missing epoch file is a new store under any key. Planted by rewriting the one
    # expression in a copy of session.cpp, so core's own lines (its budget) carry no plant; gone, it fails here.
    set(oldopen_from "return key_is_new ? out.save(0, 0)")
    file(READ ${PROJECT_SOURCE_DIR}/link/session.cpp oldopen_src)
    string(FIND "${oldopen_src}" "${oldopen_from}" oldopen_at)
    if(oldopen_at EQUAL -1)
        message(FATAL_ERROR "core_link_mut_oldopen: session.cpp no longer has '${oldopen_from}'; plant the old open again")
    endif()
    string(REPLACE "${oldopen_from}" "return (key_is_new || true) ? out.save(0, 0)" oldopen_src "${oldopen_src}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/mut_oldopen/session.cpp "${oldopen_src}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/link/session.cpp)
    add_library(core_link_mut_oldopen STATIC ${PROJECT_SOURCE_DIR}/link/socket.cpp ${PROJECT_SOURCE_DIR}/link/bootstrap.cpp
                ${PROJECT_SOURCE_DIR}/link/codec.cpp ${CMAKE_CURRENT_BINARY_DIR}/mut_oldopen/session.cpp)
    target_include_directories(core_link_mut_oldopen PUBLIC ${PROJECT_SOURCE_DIR})
    target_link_libraries(core_link_mut_oldopen PUBLIC nexus_core_platform nexus_core_crypto $<$<BOOL:${WIN32}>:ws2_32>)
    target_compile_options(core_link_mut_oldopen PRIVATE ${core_warnings})
    add_executable(core_link_epoch_walk_mut_oldopen link_epoch_walk.cpp)
    target_compile_definitions(core_link_epoch_walk_mut_oldopen PRIVATE ${test_definitions})
    target_link_libraries(core_link_epoch_walk_mut_oldopen PRIVATE core_link_mut_oldopen)
    target_include_directories(core_link_epoch_walk_mut_oldopen PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_link_epoch_walk_mut_oldopen PRIVATE ${core_warnings})
endif()
if(NEXUS_CORE_FUZZ)
    add_executable(fuzz_rescue_vt fuzz_rescue_vt.cpp)
    target_link_libraries(fuzz_rescue_vt PRIVATE nexus_core_rescue -fsanitize=fuzzer)
    target_compile_options(fuzz_rescue_vt PRIVATE ${core_warnings})
endif()

# The checks refuse what they must, as planted. expect_refusal.cmake runs a command and passes only when it fails
# with the message given.
set(expect ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
function(core_check_test name expect_text)
    string(REPLACE ";" "|" command "${ARGN}")
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DEXPECT=${expect_text}" -P ${expect})
    set_tests_properties(${name} PROPERTIES LABELS check)
endfunction()
set(inputs ${PROJECT_SOURCE_DIR}/cmake/core_inputs_check.cmake)
core_check_test(core_inputs_planted_prax "core links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=${core_platform} -DLIBRARIES=libc.so.6,libprax.so -P ${inputs})
core_check_test(core_inputs_planted_other "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libssl.so.3 -P ${inputs})
core_check_test(core_inputs_planted_empty "found no library"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES= -P ${inputs})
# And pass what they must: an allowed list.
core_check_test(core_inputs_planted_san "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libasan.so.8 -P ${inputs})
core_check_test(core_inputs_planted_san_apple "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=apple -DLIBRARIES=/usr/lib/libSystem.B.dylib,@rpath/libclang_rt.asan_osx_dynamic.dylib -P ${inputs})
core_check_test(core_inputs_planted_prax_san "core links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libprax.so -P ${inputs})
add_test(NAME core_inputs_allowed COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux
    -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6 -P ${inputs})
add_test(NAME core_inputs_allowed_san_linux COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON
    -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6,libasan.so.8,libubsan.so.1,libtsan.so.2,libresolv.so.2 -P ${inputs})
add_test(NAME core_inputs_allowed_san_apple COMMAND ${CMAKE_COMMAND} -DPLATFORM=apple -DSANITIZED=ON
    -DLIBRARIES=/usr/lib/libSystem.B.dylib,/usr/lib/libc++.1.dylib,@rpath/libclang_rt.asan_osx_dynamic.dylib,@rpath/libclang_rt.tsan_osx_dynamic.dylib -P ${inputs})
add_test(NAME core_inputs_allowed_windows COMMAND ${CMAKE_COMMAND} -DPLATFORM=windows
    -DLIBRARIES=kernel32.dll,advapi32.dll,ws2_32.dll -P ${inputs})
set_tests_properties(core_inputs_allowed core_inputs_allowed_san_linux core_inputs_allowed_san_apple core_inputs_allowed_windows
    PROPERTIES LABELS check)

add_test(NAME core_macos_team_signing COMMAND ${CMAKE_COMMAND} "-DROOT=${PROJECT_SOURCE_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/macos_team_signing_check.cmake")
set_tests_properties(core_macos_team_signing PROPERTIES LABELS unit TIMEOUT 30)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_test(NAME core_macos_signing_check COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_BINARY_DIR}/macos_signing_test"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/macos_signing_check.cmake")
    set_tests_properties(core_macos_signing_check PROPERTIES LABELS unit TIMEOUT 60)
    # A signed bundle's files are in it before its signing, under a parallel make and Ninja (a probe project built
    # from nothing with core's signing functions), and a signed bundle with a bundle-source file is refused.
    add_test(NAME core_macos_bundle_sign_order COMMAND ${CMAKE_COMMAND}
        "-DROOT=${PROJECT_SOURCE_DIR}" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/macos_bundle_sign_order"
        "-DC_COMPILER=${CMAKE_C_COMPILER}"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/macos_bundle_sign_order_check.cmake")
    set_tests_properties(core_macos_bundle_sign_order PROPERTIES LABELS functional TIMEOUT 240)
    if(TARGET nexus_app)
        # The real Nexus.app as this build made it (.github/core-build.sh checks the same after its parallel build).
        add_test(NAME core_macos_nexus_app_signature
            COMMAND /usr/bin/codesign --verify --deep --strict --verbose=2 "$<TARGET_BUNDLE_DIR:nexus_app>")
        set_tests_properties(core_macos_nexus_app_signature PROPERTIES LABELS functional TIMEOUT 60)
    endif()
endif()

# Compile-time smart-C++ safety gates: verify ignoring a [[nodiscard]] Status or omitting an enum case refuses to build.
add_library(core_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(core_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(core_nodiscard_planted_obj PRIVATE ${core_warnings})
target_compile_features(core_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(core_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(core_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(core_switch_enum_planted_obj PRIVATE ${core_warnings})
target_compile_features(core_switch_enum_planted_obj PRIVATE cxx_std_17)

set(planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(planted_config_arg --config $<CONFIG>)
endif()
set(expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(expect_switch_msg "C4061")
endif()
core_check_test(core_nodiscard_planted "nodiscard"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target core_nodiscard_planted_obj ${planted_config_arg})
core_check_test(core_switch_enum_planted "${expect_switch_msg}"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target core_switch_enum_planted_obj ${planted_config_arg})
add_library(core_rescue_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_rescue/nodiscard.cpp)
target_include_directories(core_rescue_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(core_rescue_nodiscard_planted_obj PRIVATE ${core_warnings})
target_compile_features(core_rescue_nodiscard_planted_obj PRIVATE cxx_std_17)
add_library(core_rescue_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_rescue/switch_enum.cpp)
target_include_directories(core_rescue_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(core_rescue_switch_enum_planted_obj PRIVATE ${core_warnings})
target_compile_features(core_rescue_switch_enum_planted_obj PRIVATE cxx_std_17)
core_check_test(core_rescue_nodiscard_planted "nodiscard"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target core_rescue_nodiscard_planted_obj ${planted_config_arg})
core_check_test(core_rescue_switch_enum_planted "${expect_switch_msg}"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target core_rescue_switch_enum_planted_obj ${planted_config_arg})
# Every test that builds a target inside CMAKE_BINARY_DIR holds the one lock nexus_build_dir, in every area. In the
# unified build the areas share one build directory, and two builds at once in one directory fail ("ninja: error:
# opening deps log: No such file or directory"). A lock named for each area let two areas' tests run together.
set_tests_properties(core_nodiscard_planted core_switch_enum_planted core_rescue_nodiscard_planted core_rescue_switch_enum_planted PROPERTIES RESOURCE_LOCK nexus_build_dir)

# The nightly has no time limit: with NEXUS_TLC_UNCAPPED no test here has a ctest TIMEOUT (0 is none).
if(NEXUS_TLC_UNCAPPED)
    get_property(core_every_test DIRECTORY PROPERTY TESTS)
    if(core_every_test)
        set_tests_properties(${core_every_test} PROPERTIES TIMEOUT 0)
    endif()
endif()
