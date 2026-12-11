add_executable(app_window_tests window_tests.cpp)
target_link_libraries(app_window_tests PRIVATE nexus_app_window)
target_compile_options(app_window_tests PRIVATE ${app_window_warnings})
add_test(NAME app_window_tests COMMAND app_window_tests)
set_tests_properties(app_window_tests PROPERTIES LABELS "unit;functional" TIMEOUT 60)

add_executable(app_window_bench_test window_bench_test.cpp)
target_link_libraries(app_window_bench_test PRIVATE nexus_app_window)
target_compile_options(app_window_bench_test PRIVATE ${app_window_warnings})
add_test(NAME app_window_bench_test COMMAND app_window_bench_test)
set_tests_properties(app_window_bench_test PROPERTIES LABELS "functional;perf" TIMEOUT 60)

add_executable(app_window_walk window_walk.cpp)
target_link_libraries(app_window_walk PRIVATE nexus_app_window)
target_compile_options(app_window_walk PRIVATE ${app_window_warnings})

add_test(NAME build_unit_app_window_probe COMMAND app_window_probe)
set_tests_properties(build_unit_app_window_probe PROPERTIES LABELS "unit" TIMEOUT 30)

add_test(
    NAME app_window_gen_bindings_fallback_test
    COMMAND "${CMAKE_COMMAND}"
        "-DGEN_SCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/../cmake/gen_bindings_fallback.cmake"
        "-DBINDINGS_STAR=${CMAKE_CURRENT_SOURCE_DIR}/../../../game/views/bindings.star"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/gen_bindings_fallback_test.cmake"
)
set_tests_properties(app_window_gen_bindings_fallback_test PROPERTIES LABELS "unit" TIMEOUT 30)
