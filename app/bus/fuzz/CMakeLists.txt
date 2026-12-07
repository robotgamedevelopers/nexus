set(NEXUS_APP_BUS_FUZZ_RUNTIME "-fsanitize=fuzzer" CACHE STRING "LibFuzzer runtime")

add_executable(fuzz_bus_codec_scanner fuzz_bus_codec_scanner.cpp)
target_link_libraries(fuzz_bus_codec_scanner PRIVATE nexus_app_bus ${NEXUS_APP_BUS_FUZZ_RUNTIME})
target_include_directories(fuzz_bus_codec_scanner PRIVATE ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(fuzz_bus_codec_scanner PRIVATE ${app_bus_warnings})

add_executable(bus_fuzz_seed_gen gen_seeds.cpp)
target_link_libraries(bus_fuzz_seed_gen PRIVATE nexus_app_bus)
target_include_directories(bus_fuzz_seed_gen PRIVATE ${PROJECT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(bus_fuzz_seed_gen PRIVATE ${app_bus_warnings})
