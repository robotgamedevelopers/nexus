set(APP_STORE_FUZZ_RUNTIME "-fsanitize=fuzzer" CACHE STRING "LibFuzzer runtime")

add_executable(fuzz_store_journal fuzz_store_journal.cpp)
target_link_libraries(fuzz_store_journal PRIVATE nexus_app_store ${APP_STORE_FUZZ_RUNTIME})
target_include_directories(fuzz_store_journal PRIVATE ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(fuzz_store_journal PRIVATE ${app_store_warnings})

add_executable(store_fuzz_seed_gen gen_seeds.cpp)
target_link_libraries(store_fuzz_seed_gen PRIVATE nexus_app_store)
target_include_directories(store_fuzz_seed_gen PRIVATE ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(store_fuzz_seed_gen PRIVATE ${app_store_warnings})
