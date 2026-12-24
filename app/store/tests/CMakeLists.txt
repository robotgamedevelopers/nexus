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

add_executable(app_store_compaction_test store_compaction_test.cpp)
target_compile_definitions(app_store_compaction_test PRIVATE ${test_defs})
target_link_libraries(app_store_compaction_test PRIVATE nexus_app_store Threads::Threads)
target_compile_options(app_store_compaction_test PRIVATE ${app_store_warnings})
add_test(NAME app_store_compaction_unit COMMAND app_store_compaction_test --unit WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_store_compaction_unit PROPERTIES LABELS unit TIMEOUT 60)
set(compaction_run_dir ${CMAKE_CURRENT_BINARY_DIR}/run_compaction)
file(MAKE_DIRECTORY ${compaction_run_dir})
add_test(NAME app_store_compaction_functional COMMAND app_store_compaction_test --functional
         WORKING_DIRECTORY ${compaction_run_dir})
set_tests_properties(app_store_compaction_functional PROPERTIES LABELS functional TIMEOUT 120)

# Not a test: times compaction on a large store (in line, and begin / off-thread build / finish) for the record.
add_executable(app_store_compaction_bench compaction_bench.cpp)
target_link_libraries(app_store_compaction_bench PRIVATE nexus_app_store Threads::Threads)
target_compile_options(app_store_compaction_bench PRIVATE ${app_store_warnings})

add_executable(app_store_compaction_walk store_compaction_walk.cpp)
target_compile_definitions(app_store_compaction_walk PRIVATE ${test_defs})
target_link_libraries(app_store_compaction_walk PRIVATE nexus_app_store)
target_compile_options(app_store_compaction_walk PRIVATE ${app_store_warnings})

add_executable(app_store_walk store_walk.cpp)
target_compile_definitions(app_store_walk PRIVATE ${test_defs})
target_link_libraries(app_store_walk PRIVATE nexus_app_store)
target_compile_options(app_store_walk PRIVATE ${app_store_warnings})

add_executable(app_store_fuzz_corpus_test fuzz_corpus_test.cpp)
target_link_libraries(app_store_fuzz_corpus_test PRIVATE nexus_app_store)
target_include_directories(app_store_fuzz_corpus_test PRIVATE ${PROJECT_SOURCE_DIR}/fuzz)
target_compile_definitions(app_store_fuzz_corpus_test PRIVATE
    ${test_defs}
    NEXUS_STORE_FUZZ_CORPUS_DIR="${PROJECT_SOURCE_DIR}/tests/fuzz_corpus")
target_compile_options(app_store_fuzz_corpus_test PRIVATE ${app_store_warnings})
add_test(NAME app_store_fuzz_corpus_test COMMAND app_store_fuzz_corpus_test)
set_tests_properties(app_store_fuzz_corpus_test PROPERTIES LABELS check TIMEOUT 30)

add_library(app_store_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(app_store_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_store_nodiscard_planted_obj PRIVATE ${app_store_warnings})
target_compile_features(app_store_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(app_store_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(app_store_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR})
target_compile_options(app_store_switch_enum_planted_obj PRIVATE ${app_store_warnings})
target_compile_features(app_store_switch_enum_planted_obj PRIVATE cxx_std_17)

set(store_expect_script ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
set(store_planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(store_planted_config_arg --config $<CONFIG>)
endif()
set(store_expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(store_expect_switch_msg "C4061")
endif()
string(REPLACE ";" "|" store_nd_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_store_nodiscard_planted_obj;${store_planted_config_arg}")
string(REPLACE ";" "|" store_sw_cmd "${CMAKE_COMMAND};--build;${CMAKE_BINARY_DIR};--target;app_store_switch_enum_planted_obj;${store_planted_config_arg}")
add_test(NAME app_store_nodiscard_planted COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${store_nd_cmd}" "-DEXPECT=nodiscard" -P ${store_expect_script})
add_test(NAME app_store_switch_enum_planted COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${store_sw_cmd}" "-DEXPECT=${store_expect_switch_msg}" -P ${store_expect_script})
# One lock for every test that builds inside the build directory: core/tests/CMakeLists.txt says why.
set_tests_properties(app_store_nodiscard_planted app_store_switch_enum_planted
    PROPERTIES LABELS check RESOURCE_LOCK nexus_build_dir)

add_executable(app_store_dst_torture_test store_dst_torture_test.cpp)
target_compile_definitions(app_store_dst_torture_test PRIVATE ${test_defs})
target_link_libraries(app_store_dst_torture_test PRIVATE nexus_app_store)
target_compile_options(app_store_dst_torture_test PRIVATE ${app_store_warnings})
add_test(NAME app_store_dst_torture COMMAND app_store_dst_torture_test --seeds=1000)
set_tests_properties(app_store_dst_torture PROPERTIES LABELS functional TIMEOUT 60)

# A store snapshot written and read a piece at a time, whatever its size (swap row 3.6; audit 06 M9).
add_executable(app_store_snapshot_stream_test snapshot_stream_test.cpp)
target_compile_definitions(app_store_snapshot_stream_test PRIVATE ${test_defs})
target_link_libraries(app_store_snapshot_stream_test PRIVATE nexus_app_store)
target_compile_options(app_store_snapshot_stream_test PRIVATE ${app_store_warnings})
add_test(NAME app_store_snapshot_stream_unit COMMAND app_store_snapshot_stream_test --unit)
set_tests_properties(app_store_snapshot_stream_unit PROPERTIES LABELS unit TIMEOUT 60)
# More than 4 GiB generated and dropped as it goes; CPU only (no files, no time), labelled functional for its length
# (3-8 s on CI's Linux legs).
add_test(NAME app_store_snapshot_stream_past_4gib COMMAND app_store_snapshot_stream_test --past-4gib)
set_tests_properties(app_store_snapshot_stream_past_4gib PROPERTIES LABELS functional TIMEOUT 60)
add_test(NAME app_store_snapshot_stream_functional COMMAND app_store_snapshot_stream_test --functional
         WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_store_snapshot_stream_functional PROPERTIES LABELS functional TIMEOUT 60)
