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
