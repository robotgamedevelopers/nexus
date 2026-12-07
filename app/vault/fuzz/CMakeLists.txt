set(NEXUS_VAULT_FUZZ_RUNTIME "-fsanitize=fuzzer" CACHE STRING "LibFuzzer runtime")

add_executable(fuzz_vault_envelope fuzz_vault_envelope.cpp)
target_link_libraries(fuzz_vault_envelope PRIVATE nexus_app_vault ${NEXUS_VAULT_FUZZ_RUNTIME})
target_include_directories(fuzz_vault_envelope PRIVATE ${PROJECT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(fuzz_vault_envelope PRIVATE ${vault_warnings})

add_executable(vault_fuzz_seed_gen gen_seeds.cpp)
target_link_libraries(vault_fuzz_seed_gen PRIVATE nexus_app_vault)
target_include_directories(vault_fuzz_seed_gen PRIVATE ${PROJECT_SOURCE_DIR}/include ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(vault_fuzz_seed_gen PRIVATE ${vault_warnings})
