if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(a13_test_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(a13_test_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(a13_test_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

set(NEXUS_S1_PRELUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../scripts/prelude")

if(NEXUS_STARLARK_TESTS)
    add_executable(nexus_a13_starlark_test starlark_test.cpp)
    target_link_libraries(nexus_a13_starlark_test PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_starlark_test PRIVATE ${a13_test_warnings})
    target_compile_definitions(nexus_a13_starlark_test PRIVATE
        NEXUS_S1_PRELUDE_DIR="${NEXUS_S1_PRELUDE_DIR}")
    add_test(NAME a13_starlark_unit COMMAND nexus_a13_starlark_test)
    # functional: its reload races pace the writer with real-time sleeps (2 ms and 5 ms) while reader threads run.
    set_tests_properties(a13_starlark_unit PROPERTIES TIMEOUT 120 LABELS functional)
    # The 100 ms reload budget is a wall-clock measurement, not a per-commit gate: label nightly, so per-commit CI
    # (-LE '^nightly$') leaves it to the nightly's v2-nightly-tier. a13_starlark_unit holds the reload by count.
    add_test(NAME a13_starlark_reload_bench COMMAND nexus_a13_starlark_test --reload-bench)
    set_tests_properties(a13_starlark_reload_bench PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE LABELS "perf;nightly")

    # The deadline is the script's own CPU time, on a held clock.
    add_executable(nexus_a13_eval_clock_test eval_clock_test.cpp)
    target_link_libraries(nexus_a13_eval_clock_test PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_eval_clock_test PRIVATE ${a13_test_warnings})
    add_test(NAME a13_starlark_eval_clock COMMAND nexus_a13_eval_clock_test)
    set_tests_properties(a13_starlark_eval_clock PROPERTIES TIMEOUT 60)

    # The same on the machine's clocks. The host capability waits real time, so it is functional.
    add_executable(nexus_a13_host_deadline_test host_deadline_test.cpp)
    target_link_libraries(nexus_a13_host_deadline_test PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_host_deadline_test PRIVATE ${a13_test_warnings})
    add_test(NAME a13_starlark_host_deadline COMMAND nexus_a13_host_deadline_test)
    set_tests_properties(a13_starlark_host_deadline PROPERTIES LABELS functional TIMEOUT 60)

    add_executable(nexus_a13_torture_fuzz starlark_torture_fuzz.cpp)
    target_link_libraries(nexus_a13_torture_fuzz PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_torture_fuzz PRIVATE ${a13_test_warnings})
    target_compile_definitions(nexus_a13_torture_fuzz PRIVATE
        NEXUS_S1_PRELUDE_DIR="${NEXUS_S1_PRELUDE_DIR}")
    add_test(NAME a13_starlark_torture_fuzz COMMAND nexus_a13_torture_fuzz)
    set_tests_properties(a13_starlark_torture_fuzz PROPERTIES TIMEOUT 120)

    add_executable(nexus_a13_hotpath_bench starlark_hotpath_bench.cpp)
    target_link_libraries(nexus_a13_hotpath_bench PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_hotpath_bench PRIVATE ${a13_test_warnings})
    target_compile_definitions(nexus_a13_hotpath_bench PRIVATE
        NEXUS_S1_PRELUDE_DIR="${NEXUS_S1_PRELUDE_DIR}")
    add_test(NAME a13_starlark_hotpath_bench COMMAND nexus_a13_hotpath_bench)
    set_tests_properties(a13_starlark_hotpath_bench PROPERTIES TIMEOUT 120)
endif()

add_executable(nexus_a13_walk starlark_walk.cpp)
target_link_libraries(nexus_a13_walk PRIVATE nexus_app_starlark)
target_compile_options(nexus_a13_walk PRIVATE ${a13_test_warnings})
target_compile_definitions(nexus_a13_walk PRIVATE
    NEXUS_S1_PRELUDE_DIR="${NEXUS_S1_PRELUDE_DIR}")
