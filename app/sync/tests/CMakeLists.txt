if(MSVC)
    set(test_defs _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(app_sync_test sync_test.cpp)
target_compile_definitions(app_sync_test PRIVATE ${test_defs})
target_link_libraries(app_sync_test PRIVATE nexus_app_sync)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(app_sync_test PRIVATE Threads::Threads)
target_compile_options(app_sync_test PRIVATE ${app_sync_warnings})

set(run_dir ${CMAKE_CURRENT_BINARY_DIR}/run)
file(MAKE_DIRECTORY ${run_dir})
add_test(NAME app_sync_unit COMMAND app_sync_test --unit WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_unit PROPERTIES LABELS unit TIMEOUT 60)

add_test(NAME app_sync_functional COMMAND app_sync_test --functional WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_functional PROPERTIES LABELS functional TIMEOUT 60)

add_executable(app_sync_walk sync_walk.cpp)
target_compile_definitions(app_sync_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_walk PRIVATE ${app_sync_warnings})
