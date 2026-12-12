if(MSVC)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set(a13_test_warnings /W4 /WX /permissive- -Wconversion -Wswitch-enum)
    else()
        set(a13_test_warnings /W4 /WX /permissive- /w44061 /w44062)
    endif()
else()
    set(a13_test_warnings -Wall -Wextra -Wpedantic -Werror -Wconversion -Wswitch-enum)
endif()

set(NEXUS_S1_PRELUDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../game/prelude")

if(NEXUS_STARLARK_TESTS)
    add_executable(nexus_a13_starlark_test starlark_test.cpp)
    target_link_libraries(nexus_a13_starlark_test PRIVATE nexus_app_starlark)
    target_compile_options(nexus_a13_starlark_test PRIVATE ${a13_test_warnings})
    target_compile_definitions(nexus_a13_starlark_test PRIVATE
        NEXUS_S1_PRELUDE_DIR="${NEXUS_S1_PRELUDE_DIR}")
    add_test(NAME a13_starlark_unit COMMAND nexus_a13_starlark_test --unit)
    set_tests_properties(a13_starlark_unit PROPERTIES TIMEOUT 120 LABELS unit)
    add_test(NAME a13_starlark_functional COMMAND nexus_a13_starlark_test --functional)
    set_tests_properties(a13_starlark_functional PROPERTIES TIMEOUT 120 LABELS functional)
    # The 100 ms release gate measures wall time. Keep other CPU-heavy CTests
    # off the benchmark's cores without serializing the rest of the A13 suite.
    add_test(NAME a13_starlark_reload_bench COMMAND nexus_a13_starlark_test --reload-bench)
    set_tests_properties(a13_starlark_reload_bench PROPERTIES TIMEOUT 120 LABELS perf RUN_SERIAL TRUE)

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
