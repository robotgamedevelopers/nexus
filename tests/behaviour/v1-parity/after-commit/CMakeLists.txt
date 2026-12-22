# Roadmap row 3.8 (t-sp-after-commit): in-memory side effects apply only after their commit succeeds.
# One suite per area. Each check injects a failed store commit with a fault knob the tree already has (MemFs
# fail_next_write / a failing sync_dir, a refusing bus backend, the store's payload cap, a failing job store) and
# asserts the right outcome. A suite with a check that still fails carries v1-parity-expected-fail and a row in
# ../expected-fail.tsv with its count of passing checks; the fix for a site raises that count in its own pull request,
# and a suite whose checks all pass is GATE (drivers, row 3.8 part 2).
# The sites and why each was chosen are in the row's pull request. No real time, sockets or network.

# GATE: every check of the suite passes, so it carries no v1-parity-expected-fail and is named in ../gate.txt.
function(after_commit_suite area src)
    cmake_parse_arguments(S "GATE" "" "" ${ARGN})
    set(exe v1_parity_after_commit_${area}_test)
    add_executable(${exe} ${src})
    target_link_libraries(${exe} PRIVATE ${S_UNPARSED_ARGUMENTS})
    target_include_directories(${exe} PRIVATE "${NEXUS_V1_PARITY_ROOT}")
    target_compile_features(${exe} PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(${exe} PRIVATE /W4 /WX /permissive- /utf-8)
        target_compile_definitions(${exe} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${exe} PRIVATE -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
    endif()
    add_test(NAME v1_parity_after_commit_${area} COMMAND ${exe})
    if(S_GATE)
        set(labels "v1-parity;unit")
    else()
        set(labels "v1-parity;unit;v1-parity-expected-fail")
    endif()
    # Each run keeps any state under its own pid-named directory (../common/work_dir.h) or in memory, so the
    # suites run in parallel.
    set_tests_properties(v1_parity_after_commit_${area} PROPERTIES
        LABELS "${labels}"
        TIMEOUT 60
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

find_package(Threads REQUIRED)

after_commit_suite(bus     after_commit_bus_test.cpp     nexus_app_engine)
after_commit_suite(drivers after_commit_drivers_test.cpp GATE nexus_app_drivers)
after_commit_suite(engine  after_commit_engine_test.cpp  nexus_app_engine)
after_commit_suite(sync    after_commit_sync_test.cpp    nexus_app_sync Threads::Threads)
after_commit_suite(jobs    after_commit_jobs_test.cpp    nexus_app_jobs nexus_app_migration_cutover_on)
