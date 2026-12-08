set(NEXUS_FUZZ_RUNTIME "-fsanitize=fuzzer" CACHE STRING "LibFuzzer runtime link flag or archive")
option(NEXUS_FUZZ_USE_OPENSSL "Link OpenSSL libcrypto into fuzz_crypto_ocb for differential fuzzing" ON)

set(fuzz_libs
    nexus_core_platform
    nexus_core_boot
    nexus_core_record
    nexus_core_crypto
    nexus_core_link
    nexus_core_held
    nexus_core_schema
    nexus_core_interface
    nexus_core_supervisor)

function(add_nexus_fuzz_target name source)
    add_executable(${name} ${source})
    target_link_libraries(${name} PRIVATE ${fuzz_libs} ${NEXUS_FUZZ_RUNTIME})
    target_include_directories(${name} PRIVATE
        ${PROJECT_SOURCE_DIR}
        ${PROJECT_SOURCE_DIR}/gen
        ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${core_warnings})
endfunction()

add_nexus_fuzz_target(fuzz_link_packet fuzz_link_packet.cpp)
add_nexus_fuzz_target(fuzz_interface_frame fuzz_interface_frame.cpp)
add_nexus_fuzz_target(fuzz_core_record fuzz_core_record.cpp)
add_nexus_fuzz_target(fuzz_boot_and_supervisor fuzz_boot_and_supervisor.cpp)
add_nexus_fuzz_target(fuzz_crypto_ocb fuzz_crypto_ocb.cpp)

if(NEXUS_FUZZ_USE_OPENSSL)
    find_package(OpenSSL REQUIRED)
    target_link_libraries(fuzz_crypto_ocb PRIVATE OpenSSL::Crypto)
    target_compile_definitions(fuzz_crypto_ocb PRIVATE NEXUS_FUZZ_HAS_OPENSSL=1)
endif()

add_executable(fuzz_seed_gen gen_seeds.cpp)
target_link_libraries(fuzz_seed_gen PRIVATE ${fuzz_libs})
target_include_directories(fuzz_seed_gen PRIVATE
    ${PROJECT_SOURCE_DIR}
    ${PROJECT_SOURCE_DIR}/gen
    ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(fuzz_seed_gen PRIVATE ${core_warnings})
