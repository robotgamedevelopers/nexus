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
    add_test(NAME app_jobs_test COMMAND app_jobs_test WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_test")
    set_tests_properties(app_jobs_test PROPERTIES TIMEOUT 60)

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

    # What a person marks keeps a housekeeping candidate whole (v1.0.80 b8713e11d): a scripted file system and a tree
    # in the test's own working directory, a ManualClock, no process, socket or network.
    add_executable(app_jobs_housekeep_keep_test tests/housekeep_keep_test.cpp)
    target_link_libraries(app_jobs_housekeep_keep_test PRIVATE nexus_app_jobs)
    target_include_directories(app_jobs_housekeep_keep_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_jobs_housekeep_keep_test PRIVATE ${jobs_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_housekeep_keep_test")
    add_test(NAME app_jobs_housekeep_keep_test COMMAND app_jobs_housekeep_keep_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_jobs_housekeep_keep_test")
    set_tests_properties(app_jobs_housekeep_keep_test PROPERTIES LABELS unit TIMEOUT 30)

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
    set_tests_properties(app_jobs_runner_audit_test PROPERTIES TIMEOUT 60)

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
    jobs_tlc(app_tlc_jobs_overcapacity AppJobs witnesses/WAppJobsOvercapacity.cfg invariant PROPERTY ReserveWithinCapacity NODEADLOCK)
    jobs_tlc(app_tlc_jobs_stacktimer AppJobs witnesses/WAppJobsStackTimer.cfg invariant PROPERTY TimerOnePerKey NODEADLOCK)
    jobs_tlc(app_tlc_jobs_dropendedwork AppJobs witnesses/WAppJobsDropEndedWork.cfg invariant PROPERTY EndedWorkNeverLost NODEADLOCK)
    jobs_tlc(app_tlc_jobs_autostart AppJobs witnesses/WAppJobsAutoStart.cfg invariant PROPERTY NeverAutoRestart NODEADLOCK)
    jobs_tlc(app_tlc_jobs_symlinkescape AppJobs witnesses/WAppJobsSymlinkEscape.cfg invariant PROPERTY HousekeepNoEscape NODEADLOCK)
    jobs_tlc(app_tlc_jobs_unwalledjob AppJobs witnesses/WAppJobsUnwalledJob.cfg invariant PROPERTY AllNonAdminJobsWalled NODEADLOCK)
    jobs_tlc(app_tlc_jobs_drainplan AppJobs witnesses/WAppJobsDrainPlan.cfg invariant PROPERTY PlanNeverDrained NODEADLOCK)
    jobs_tlc(app_tlc_jobs_drainfirst3 AppJobs witnesses/WAppJobsDrainFirst3.cfg invariant PROPERTY PlanNeverDrained NODEADLOCK)
    jobs_tlc(app_tlc_jobs_loseonrestart AppJobs witnesses/WAppJobsLoseOnRestart.cfg invariant PROPERTY CommittedJobSurvivesRestart NODEADLOCK)
    jobs_tlc(app_tlc_jobs_retireafterfail AppJobs witnesses/WAppJobsRetireAfterFail.cfg invariant PROPERTY ExitHeldUntilStored NODEADLOCK)
    jobs_tlc(app_tlc_jobs_lineafterfail AppJobs witnesses/WAppJobsLineAfterFail.cfg invariant PROPERTY LinesAreStored NODEADLOCK)
    foreach(seed 1 2 3)
        jobs_tlc(app_tlc_jobs_trace_${seed} AppJobsTrace AppJobsTrace.cfg pass
                 WALK app_jobs_walk DATA AppJobsTraceData SEED ${seed} STEPS 250)
    endforeach()
    jobs_tlc(app_tlc_jobs_trace_faulty AppJobsTrace AppJobsTrace.cfg deadlock
             WALK app_jobs_walk DATA AppJobsTraceData SEED 1 STEPS 1 FAULTY overcapacity)
endif()
