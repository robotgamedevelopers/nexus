# nexus engine, layer A12: Work Edges (git, PQ native forge client, headless bench worker, pinned plays runner).
# Standalone C++17 CMake subtree linking app/jobs (and core/held + core/platform). Zero UI, zero Prax, 100% PQ.
cmake_minimum_required(VERSION 3.20)
project(nexus_app_edges LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CROSSCOMPILING)
    set(tests_default OFF)
else()
    set(tests_default ON)
endif()
option(NEXUS_APP_EDGES_TESTS "Build and register A12 unit, functional, and walk tests" ${tests_default})
option(NEXUS_APP_EDGES_MODELS "Register A12 TLA+ model and trace checks" OFF)
option(NEXUS_APP_EDGES_FUZZ "Build LibFuzzer targets for A12 edges (Clang only)" OFF)

if(MSVC)
    set(edges_warnings /W4 /WX /permissive-)
else()
    set(edges_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

if(NOT TARGET nexus_app_jobs)
    if(NOT DEFINED NEXUS_APP_JOBS_TESTS)
        set(NEXUS_APP_JOBS_TESTS OFF CACHE BOOL "" FORCE)
    endif()
    if(NOT DEFINED NEXUS_CORE_TESTS)
        set(NEXUS_CORE_TESTS OFF CACHE BOOL "" FORCE)
    endif()
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../jobs" "${CMAKE_CURRENT_BINARY_DIR}/jobs" EXCLUDE_FROM_ALL)
endif()

add_library(nexus_app_edges STATIC
    edges.h
    pq.cpp
    git.cpp
    commit_identity.h
    commit_identity.cpp
    forge.cpp
    bench_worker.cpp
    audit_gate.h
    plays_runner.cpp
)
target_include_directories(nexus_app_edges PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(nexus_app_edges PUBLIC nexus_app_jobs)
target_compile_options(nexus_app_edges PRIVATE ${edges_warnings})

if(NEXUS_APP_EDGES_TESTS OR NEXUS_APP_EDGES_MODELS)
    enable_testing()
    add_executable(app_edges_test tests/edges_test.cpp)
    target_link_libraries(app_edges_test PRIVATE nexus_app_edges)
    target_include_directories(app_edges_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_test PRIVATE ${edges_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_test")
    add_test(NAME app_edges_test COMMAND app_edges_test WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_test")
    set_tests_properties(app_edges_test PROPERTIES TIMEOUT 60)

    # Commit identities from raw object bytes: SHA-1 vectors, a seeded property test of the header parser, and
    # real-git reversed witnesses (IBM037, 64 KiB+ ident, 1100 commits, duplicate author, non-commit, bad hash).
    add_executable(app_edges_identity_test tests/commit_identity_test.cpp)
    target_link_libraries(app_edges_identity_test PRIVATE nexus_app_edges)
    target_include_directories(app_edges_identity_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_identity_test PRIVATE ${edges_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_identity_test")
    add_test(NAME app_edges_identity_test COMMAND app_edges_identity_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_identity_test")
    set_tests_properties(app_edges_identity_test PROPERTIES TIMEOUT 60)

    # Differential functional test against real git (POSIX: it spawns git with posix_spawn). Per pull request a
    # sample; the nightly runs 100k cases.
    if(NOT WIN32)
        find_package(Threads REQUIRED)
        find_program(NEXUS_EDGES_DIFF_GIT git)
        if(NOT NEXUS_EDGES_DIFF_GIT)
            set(NEXUS_EDGES_DIFF_GIT "/git-not-found")
        endif()
        add_executable(app_edges_identity_diff tests/commit_identity_diff.cpp)
        target_link_libraries(app_edges_identity_diff PRIVATE nexus_app_edges Threads::Threads)
        target_compile_options(app_edges_identity_diff PRIVATE ${edges_warnings})
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_identity_diff")
        add_test(NAME app_edges_identity_diff COMMAND app_edges_identity_diff "${NEXUS_EDGES_DIFF_GIT}" 3000 20261210 4
                 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_identity_diff")
        set_tests_properties(app_edges_identity_diff PROPERTIES TIMEOUT 90 LABELS functional)
        add_test(NAME app_edges_identity_diff_100k
                 COMMAND app_edges_identity_diff "${NEXUS_EDGES_DIFF_GIT}" 100000 20261211 8
                 WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_identity_diff")
        set_tests_properties(app_edges_identity_diff_100k PROPERTIES TIMEOUT 3600 LABELS nightly)
    endif()

    # Audited edges fail closed (audit_gate.h): a sink that refuses a record stops the clone, fetch, push, forge
    # write or bench command it was for, and a refusal whose record is refused still refuses.
    add_executable(app_edges_audit_fail_test tests/edges_audit_fail_test.cpp)
    target_link_libraries(app_edges_audit_fail_test PRIVATE nexus_app_edges)
    target_include_directories(app_edges_audit_fail_test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_audit_fail_test PRIVATE ${edges_warnings})
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_audit_fail_test")
    add_test(NAME app_edges_audit_fail_test COMMAND app_edges_audit_fail_test
             WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/run/app_edges_audit_fail_test")
    set_tests_properties(app_edges_audit_fail_test PROPERTIES TIMEOUT 60 LABELS unit)

    add_executable(app_edges_walk tests/edges_walk.cpp)
    target_link_libraries(app_edges_walk PRIVATE nexus_app_edges)
    target_include_directories(app_edges_walk PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_walk PRIVATE ${edges_warnings})

    add_executable(app_edges_dst tests/edges_dst_test.cpp)
    target_link_libraries(app_edges_dst PRIVATE nexus_app_edges)
    target_include_directories(app_edges_dst PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_dst PRIVATE ${edges_warnings})
    add_test(NAME app_edges_dst COMMAND app_edges_dst --seeds 10000)
    set_tests_properties(app_edges_dst PROPERTIES TIMEOUT 60)

    add_executable(app_edges_fuzz_smoke tests/edges_fuzz.cpp)
    target_link_libraries(app_edges_fuzz_smoke PRIVATE nexus_app_edges)
    target_include_directories(app_edges_fuzz_smoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../core/tests")
    target_compile_options(app_edges_fuzz_smoke PRIVATE ${edges_warnings})
    add_test(NAME app_edges_fuzz_smoke COMMAND app_edges_fuzz_smoke)
    set_tests_properties(app_edges_fuzz_smoke PROPERTIES TIMEOUT 60)
endif()

if(NEXUS_APP_EDGES_FUZZ)
    add_executable(app_edges_fuzz tests/edges_fuzz.cpp)
    target_compile_definitions(app_edges_fuzz PRIVATE NEXUS_LIBFUZZER=1)
    target_compile_options(app_edges_fuzz PRIVATE ${edges_warnings} -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    target_link_options(app_edges_fuzz PRIVATE -fsanitize=fuzzer,address,undefined)
    target_link_libraries(app_edges_fuzz PRIVATE nexus_app_edges)
endif()

if(NEXUS_APP_EDGES_MODELS)
    if("$ENV{TLA2TOOLS_JAR}" STREQUAL "" OR NOT EXISTS "$ENV{TLA2TOOLS_JAR}")
        message(FATAL_ERROR "NEXUS_APP_EDGES_MODELS is ON but TLA2TOOLS_JAR is not set")
    endif()
    set(tlc_script "${CMAKE_CURRENT_SOURCE_DIR}/../../core/cmake/tlc.cmake")
    function(edges_tlc name module cfg expect)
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

    edges_tlc(app_tlc_edges AppEdges AppEdges.cfg pass NODEADLOCK)
    edges_tlc(app_tlc_edges_crossownercache AppEdges witnesses/WAppEdgesCrossOwnerCache.cfg invariant PROPERTY NoCrossOwnerCache NODEADLOCK)
    edges_tlc(app_tlc_edges_mergestalehead AppEdges witnesses/WAppEdgesMergeStaleHead.cfg invariant PROPERTY NoMergeStaleHead NODEADLOCK)
    edges_tlc(app_tlc_edges_pathsescape AppEdges witnesses/WAppEdgesPathsEscape.cfg invariant PROPERTY NoPathsEscapePass NODEADLOCK)
    edges_tlc(app_tlc_edges_classicalforge AppEdges witnesses/WAppEdgesClassicalForge.cfg invariant PROPERTY AllCryptoPostQuantum NODEADLOCK)
    edges_tlc(app_tlc_edges_unreservedbench AppEdges witnesses/WAppEdgesUnreservedBench.cfg invariant PROPERTY BenchRequiresReserve NODEADLOCK)
    edges_tlc(app_tlc_edges_bypasspushguard AppEdges witnesses/WAppEdgesBypassPushGuard.cfg invariant PROPERTY PushGuardEnforced NODEADLOCK)
    edges_tlc(app_tlc_edges_doubleplayrun AppEdges witnesses/WAppEdgesDoublePlayRun.cfg invariant PROPERTY NoDoublePlayRun NODEADLOCK)
    edges_tlc(app_tlc_edges_unauditedaction AppEdges witnesses/WAppEdgesUnauditedAction.cfg invariant PROPERTY GuardedActionsAudited NODEADLOCK)
    # The push guard's object-store layout (AppEdgesPushGuard.tla): the shipped design and a reused copy hold
    # PushedSubsetChecked; each earlier design breaks it; a clean push is reachable.
    edges_tlc(app_tlc_edges_pushguard AppEdgesPushGuard AppEdgesPushGuard.cfg pass NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_reuse AppEdgesPushGuard AppEdgesPushGuardReuse.cfg pass NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_walkws AppEdgesPushGuard witnesses/WAppEdgesPushGuardWalkWs.cfg invariant PROPERTY PushedSubsetChecked NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_stalecopy AppEdgesPushGuard witnesses/WAppEdgesPushGuardStaleCopy.cfg invariant PROPERTY PushedSubsetChecked NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_ingestonly AppEdgesPushGuard witnesses/WAppEdgesPushGuardIngestOnly.cfg invariant PROPERTY PushedSubsetChecked NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_nolease AppEdgesPushGuard witnesses/WAppEdgesPushGuardNoLease.cfg invariant PROPERTY PushedSubsetChecked NODEADLOCK)
    edges_tlc(app_tlc_edges_pushguard_canpush AppEdgesPushGuard witnesses/WAppEdgesPushGuardCanPush.cfg invariant PROPERTY NothingEverPushed NODEADLOCK)
    foreach(seed 1 2 3)
        edges_tlc(app_tlc_edges_trace_${seed} AppEdgesTrace AppEdgesTrace.cfg pass
                  WALK app_edges_walk DATA AppEdgesTraceData SEED ${seed} STEPS 250)
    endforeach()
    edges_tlc(app_tlc_edges_trace_faulty AppEdgesTrace AppEdgesTrace.cfg deadlock
              WALK app_edges_walk DATA AppEdgesTraceData SEED 1 STEPS 1 FAULTY mergestalehead)
endif()
