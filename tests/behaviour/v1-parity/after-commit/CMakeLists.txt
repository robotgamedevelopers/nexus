# Roadmap row 3.8 (t-sp-after-commit): in-memory side effects apply only after their commit succeeds.
# One suite per area. Each check injects a failed store commit with a fault knob the tree already has (MemFs
# fail_next_write / a failing sync_dir, a refusing bus backend, the store's payload cap, a failing job store) and
# asserts the right outcome. Every suite passes whole and is in the gate (../gate.txt). A new site's check that v2
# does not meet yet makes its suite a marked one: no GATE, and a row in ../expected-fail.tsv with its count of passing
# checks. The sites and why each was chosen are in the row's pull requests. No real time, sockets or network.

# GATE (first after the source): every check of the suite passes, so it is a gate suite (in ../gate.txt, no row in
# expected-fail.tsv) rather than a marked one.
function(after_commit_suite area src)
    cmake_parse_arguments(AC "GATE" "" "" ${ARGN})
    set(exe v1_parity_after_commit_${area}_test)
    add_executable(${exe} ${src})
    target_link_libraries(${exe} PRIVATE ${AC_UNPARSED_ARGUMENTS})
    target_include_directories(${exe} PRIVATE "${NEXUS_V1_PARITY_ROOT}")
    target_compile_features(${exe} PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(${exe} PRIVATE /W4 /WX /permissive- /utf-8)
        target_compile_definitions(${exe} PRIVATE _CRT_SECURE_NO_WARNINGS)
    else()
        target_compile_options(${exe} PRIVATE -Wall -Wextra -Wpedantic -Werror -Wswitch-enum)
    endif()
    add_test(NAME v1_parity_after_commit_${area} COMMAND ${exe})
    # Each run keeps any state under its own pid-named directory (../common/work_dir.h) or in memory, so the
    # suites run in parallel.
    if(AC_GATE)
        set(labels "v1-parity;unit")
    else()
        set(labels "v1-parity;unit;v1-parity-expected-fail")
    endif()
    set_tests_properties(v1_parity_after_commit_${area} PROPERTIES
        LABELS "${labels}"
        # A sanitizer report or runtime error fails the test whatever it exits with; the inverse step
        # (../inverse_step.py) rejects the same words and requires exit 1 for a marked suite.
        FAIL_REGULAR_EXPRESSION "Sanitizer;runtime error:"
        TIMEOUT 60
        WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

find_package(Threads REQUIRED)

after_commit_suite(bus     after_commit_bus_test.cpp     GATE nexus_app_engine)
after_commit_suite(drivers after_commit_drivers_test.cpp GATE nexus_app_drivers)
after_commit_suite(engine  after_commit_engine_test.cpp  GATE nexus_app_engine)
after_commit_suite(sync    after_commit_sync_test.cpp    GATE nexus_app_sync Threads::Threads)
after_commit_suite(jobs    after_commit_jobs_test.cpp    GATE nexus_app_jobs nexus_app_migration_cutover_on)
after_commit_suite(store   after_commit_store_test.cpp   GATE nexus_app_engine)
