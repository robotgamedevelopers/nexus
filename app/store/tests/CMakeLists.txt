if(MSVC)
    set(test_defs _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(app_store_test store_test.cpp)
target_compile_definitions(app_store_test PRIVATE ${test_defs})
target_link_libraries(app_store_test PRIVATE nexus_app_store)
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(app_store_test PRIVATE Threads::Threads)
target_compile_options(app_store_test PRIVATE ${app_store_warnings})

set(run_dir ${CMAKE_CURRENT_BINARY_DIR}/run)
file(MAKE_DIRECTORY ${run_dir})
add_test(NAME app_store_unit COMMAND app_store_test --unit WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_store_unit PROPERTIES LABELS unit TIMEOUT 60)

add_test(NAME app_store_functional COMMAND app_store_test --functional WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_store_functional PROPERTIES LABELS functional TIMEOUT 60)

add_executable(app_store_walk store_walk.cpp)
target_compile_definitions(app_store_walk PRIVATE ${test_defs})
target_link_libraries(app_store_walk PRIVATE nexus_app_store)
target_compile_options(app_store_walk PRIVATE ${app_store_warnings})
