# nexus engine, layer A6: jobs, timers, reserve slots, ledger, housekeeping & audit log.
# Standalone C++17 CMake subtree linking core/held (and core/platform), zero UI, zero Prax.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_jobs LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_APP_JOBS_TESTS "Build and register A6 unit, functional, and walk tests" ${tests_default})
option(NEXUS_APP_JOBS_MODELS "Register A6 TLA+ model and trace checks" OFF)
option(NEXUS_APP_JOBS_FUZZ "Build LibFuzzer targets for A6 jobs (Clang only)" OFF)

if(MSVC)
    set(jobs_warnings /W4 /WX /permissive-)
else()
    set(jobs_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

if(NOT TARGET nexus_core_held)
    if(NOT DEFINED NEXUS_CORE_TESTS)
        set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../../core" "${CMAKE_CURRENT_BINARY_DIR}/core" EXCLUDE_FROM_ALL)
endif()

add_library(nexus_app_jobs STATIC
    jobs.h
    audit.cpp
    runner.cpp
    timers.cpp
    ledger.cpp
    reserve.cpp
    housekeep.cpp
)
target_include_directories(nexus_app_jobs PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
if(NOT TARGET nexus_app_vault)
    if(NOT DEFINED NEXUS_VAULT_TESTS)
        set(NEXUS_VAULT_TESTS OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../vault" "${CMAKE_CURRENT_BINARY_DIR}/vault" EXCLUDE_FROM_ALL)
endif()
target_link_libraries(nexus_app_jobs PUBLIC nexus_core_held nexus_app_vault)
target_compile_options(nexus_app_jobs PRIVATE ${jobs_warnings})

if(NEXUS_APP_JOBS_TESTS OR NEXUS_APP_JOBS_MODELS)
    enable_testing()
    add_executable(app_jobs_test tests/jobs_test.cpp)
    target_link_libraries(app_jobs_test PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_test PRIVATE ${jobs_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_test")
    # The in-memory cases do not share the functional test's workspace, processes or local socket.
    add_test(NAME app_jobs_unit COMMAND app_jobs_test --unit)
    set_tests_properties(app_jobs_unit PROPERTIES LABELS unit TIMEOUT 30)
    add_test(NAME app_jobs_test COMMAND app_jobs_test --functional
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_test")
    set_tests_properties(app_jobs_test PROPERTIES LABELS functional TIMEOUT 60)

    add_executable(app_jobs_audit_restart tests/audit_restart.cpp)
    target_link_libraries(app_jobs_audit_restart PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_audit_restart PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_audit_restart PRIVATE ${jobs_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_audit_restart")
    add_test(NAME app_jobs_audit_restart COMMAND app_jobs_audit_restart
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_audit_restart")
    set_tests_properties(app_jobs_audit_restart PROPERTIES LABELS functional TIMEOUT 30)

    # The output drain as a unit: channel selection by name and the drain loop's bounds, over scripted reads (no
    # descriptors, processes, sockets or clock).
    add_executable(app_jobs_drain_unit_test tests/drain_unit_test.cpp)
    target_link_libraries(app_jobs_drain_unit_test PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_drain_unit_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_drain_unit_test PRIVATE ${jobs_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_drain_unit_test")
    add_test(NAME app_jobs_drain_unit_test COMMAND app_jobs_drain_unit_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_drain_unit_test")
    set_tests_properties(app_jobs_drain_unit_test PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_jobs_owned_restart tests/owned_restart.cpp)
    target_link_libraries(app_jobs_owned_restart PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_owned_restart PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_owned_restart PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_owned_restart COMMAND app_jobs_owned_restart)
    set_tests_properties(app_jobs_owned_restart PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_jobs_walk tests/jobs_walk.cpp)
    target_link_libraries(app_jobs_walk PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_walk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_walk PRIVATE ${jobs_warnings})

    add_executable(app_jobs_runner_audit_test tests/runner_audit_test.cpp)
    target_link_libraries(app_jobs_runner_audit_test PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_runner_audit_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_runner_audit_test PRIVATE ${jobs_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_runner_audit_test")
    add_test(NAME app_jobs_runner_audit_test COMMAND app_jobs_runner_audit_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_runner_audit_test")
    set_tests_properties(app_jobs_runner_audit_test PROPERTIES TIMEOUT 60 LABELS functional)

    add_executable(app_jobs_retirement tests/retirement.cpp)
    target_link_libraries(app_jobs_retirement PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_retirement PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_retirement PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_retirement COMMAND app_jobs_retirement)
    set_tests_properties(app_jobs_retirement PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_jobs_dst tests/jobs_dst_test.cpp)
    target_link_libraries(app_jobs_dst PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_dst PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_dst PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_dst COMMAND app_jobs_dst --seeds 10000)
    set_tests_properties(app_jobs_dst PROPERTIES TIMEOUT 60)

    add_executable(app_jobs_fuzz_smoke tests/jobs_fuzz.cpp)
    target_link_libraries(app_jobs_fuzz_smoke PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_fuzz_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_fuzz_smoke PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_fuzz_smoke COMMAND app_jobs_fuzz_smoke)
    set_tests_properties(app_jobs_fuzz_smoke PROPERTIES TIMEOUT 60)

    add_executable(app_jobs_reserve_save tests/reserve_save.cpp)
    target_link_libraries(app_jobs_reserve_save PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_reserve_save PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_reserve_save PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_reserve_save COMMAND app_jobs_reserve_save)
    set_tests_properties(app_jobs_reserve_save PROPERTIES LABELS unit TIMEOUT 30)

    add_executable(app_jobs_bench tests/jobs_bench.cpp)
    target_link_libraries(app_jobs_bench PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_bench PRIVATE ${jobs_warnings})
    add_test(NAME app_jobs_bench COMMAND app_jobs_bench --iters 200000)
    set_tests_properties(app_jobs_bench PROPERTIES TIMEOUT 60)
endif()

if(NEXUS_APP_JOBS_FUZZ)
    add_executable(app_jobs_fuzz tests/jobs_fuzz.cpp)
    target_compile_definitions(app_jobs_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(app_jobs_fuzz PRIVATE ${jobs_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(app_jobs_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(app_jobs_fuzz PRIVATE nexus_app_jobs)
endif()

if(NEXUS_APP_JOBS_MODELS)
    if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
        message(FATAL_ERROR "NEXUS_APP_JOBS_MODELS is ON but TLA2TOOLS_JAR is not set")
    endif()
    set(tlc_script "${CMAKE_CURRENT_SOURCE_DIR}/../../core/cmake/tlc.cmake")
    function(jobs_tlc name module cfg expect)
        cmake_parse_arguments(T "NODEADLOCK" "PROPERTY;WALK;DATA;SEED;STEPS;FAULTY" "" ${ARGN})
        set(defs -DWORK=${CMAKE_CURRENT_BINARY_DIR}/models/work/${name}
                 -DMODELS=${CMAKE_CURRENT_SOURCE_DIR}/models
                 -DMODULE=${module} -DCFG=${cfg} -DEXPECT=${expect})
        if(T_PROPERTY)
            list(APPEND defs -DPROPERTY=${T_PROPERTY})
        endif()
        if(T_NODEADLOCK)
            list(APPEND defs -DNODEADLOCK=ON)
        endif()
        if(T_WALK)
            list(APPEND defs -DWALK=$<TARGET_FILE:${T_WALK}> -DDATA=${T_DATA} -DSEED=${T_SEED} -DSTEPS=${T_STEPS})
            if(T_FAULTY)
                list(APPEND defs -DFAULTY=${T_FAULTY})
            endif()
        endif()
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} ${defs} -P ${tlc_script})
        set_tests_properties(${name} PROPERTIES LABELS model TIMEOUT 120)
    endfunction()

    jobs_tlc(app_tlc_jobs AppJobs AppJobs.cfg pass NODEADLOCK)
    jobs_tlc(app_tlc_jobs_reserve_save ReserveSaveTrace ReserveSaveTrace.cfg pass NODEADLOCK
             WALK app_jobs_reserve_save DATA ReserveSaveData SEED 1 STEPS 4)
    jobs_tlc(app_tlc_jobs_reserve_publish ReserveSaveTrace ReserveSaveTrace.cfg invariant PROPERTY SaveIsAtomic NODEADLOCK
             WALK app_jobs_reserve_save DATA ReserveSaveData SEED 1 STEPS 4 FAULTY publish)
    jobs_tlc(app_tlc_jobs_overcapacity AppJobs witnesses/WAppJobsOvercapacity.cfg invariant PROPERTY ReserveWithinCapacity NODEADLOCK)
    jobs_tlc(app_tlc_jobs_stacktimer AppJobs witnesses/WAppJobsStackTimer.cfg invariant PROPERTY TimerOnePerKey NODEADLOCK)
    jobs_tlc(app_tlc_jobs_dropendedwork AppJobs witnesses/WAppJobsDropEndedWork.cfg invariant PROPERTY EndedWorkNeverLost NODEADLOCK)
    jobs_tlc(app_tlc_jobs_autostart AppJobs witnesses/WAppJobsAutoStart.cfg invariant PROPERTY NeverAutoRestart NODEADLOCK)
    jobs_tlc(app_tlc_jobs_symlinkescape AppJobs witnesses/WAppJobsSymlinkEscape.cfg invariant PROPERTY HousekeepNoEscape NODEADLOCK)
    jobs_tlc(app_tlc_jobs_unwalledjob AppJobs witnesses/WAppJobsUnwalledJob.cfg invariant PROPERTY AllNonAdminJobsWalled NODEADLOCK)
    jobs_tlc(app_tlc_jobs_retirement JobRetirementTrace JobRetirementTrace.cfg pass NODEADLOCK
             WALK app_jobs_retirement DATA JobRetirementData SEED 1 STEPS 4)
    jobs_tlc(app_tlc_jobs_early_retirement JobRetirementTrace JobRetirementTrace.cfg invariant NODEADLOCK
             PROPERTY ExitSurvives WALK app_jobs_retirement DATA JobRetirementData SEED 1 STEPS 4 FAULTY early)
    jobs_tlc(app_tlc_jobs_duplicate_notice JobRetirementTrace JobRetirementTrace.cfg invariant NODEADLOCK
             PROPERTY OneNotice WALK app_jobs_retirement DATA JobRetirementData SEED 1 STEPS 4 FAULTY duplicate)
    jobs_tlc(app_tlc_jobs_dropped_report JobRetirementTrace JobRetirementTrace.cfg invariant NODEADLOCK
             PROPERTY ReportRecovered WALK app_jobs_retirement DATA JobRetirementData SEED 1 STEPS 4 FAULTY drop)
    jobs_tlc(app_tlc_jobs_lost_notice JobRetirementTrace JobRetirementTrace.cfg invariant NODEADLOCK
             PROPERTY LostNotice WALK app_jobs_retirement DATA JobRetirementData SEED 1 STEPS 4 FAULTY lost)
    jobs_tlc(app_tlc_jobs_drainplan AppJobs witnesses/WAppJobsDrainPlan.cfg invariant PROPERTY PlanNeverDrained NODEADLOCK)
    jobs_tlc(app_tlc_jobs_drainfirst3 AppJobs witnesses/WAppJobsDrainFirst3.cfg invariant PROPERTY PlanNeverDrained NODEADLOCK)
    jobs_tlc(app_tlc_jobs_loseonrestart AppJobs witnesses/WAppJobsLoseOnRestart.cfg invariant PROPERTY CommittedJobSurvivesRestart NODEADLOCK)
    jobs_tlc(app_tlc_jobs_owned_restart OwnedRestartTrace OwnedRestartTrace.cfg pass NODEADLOCK
             WALK app_jobs_owned_restart DATA OwnedRestartData SEED 1 STEPS 3)
    jobs_tlc(app_tlc_jobs_owned_split OwnedRestartTrace OwnedRestartTrace.cfg invariant PROPERTY RestartMatches NODEADLOCK
             WALK app_jobs_owned_restart DATA OwnedRestartData SEED 1 STEPS 3 FAULTY split)
    foreach(seed 1 2 3)
        jobs_tlc(app_tlc_jobs_trace_${seed} AppJobsTrace AppJobsTrace.cfg pass
                 WALK app_jobs_walk DATA AppJobsTraceData SEED ${seed} STEPS 250)
    endforeach()
    jobs_tlc(app_tlc_jobs_audit_restart AuditRestartTrace AuditRestartTrace.cfg pass NODEADLOCK
             WALK app_jobs_audit_restart DATA AuditRestartData SEED 1 STEPS 37)
    jobs_tlc(app_tlc_jobs_audit_restart_join AuditRestartTrace AuditRestartTrace.cfg invariant
             PROPERTY PrefixSurvives NODEADLOCK WALK app_jobs_audit_restart DATA AuditRestartData
             SEED 1 STEPS 37 FAULTY join)
    jobs_tlc(app_tlc_jobs_audit_restart_forget AuditRestartTrace AuditRestartTrace.cfg invariant
             PROPERTY CompleteRowRetained NODEADLOCK WALK app_jobs_audit_restart DATA AuditRestartData
             SEED 1 STEPS 37 FAULTY forget)
    jobs_tlc(app_tlc_jobs_audit_restart_continue AuditRestartTrace AuditRestartTrace.cfg invariant
             PROPERTY FlushRequiresReopen NODEADLOCK WALK app_jobs_audit_restart DATA AuditRestartData
             SEED 1 STEPS 37 FAULTY continue)
    jobs_tlc(app_tlc_jobs_trace_faulty AppJobsTrace AppJobsTrace.cfg deadlock
             WALK app_jobs_walk DATA AppJobsTraceData SEED 1 STEPS 1 FAULTY overcapacity)
endif()
