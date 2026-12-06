# Core's tests across layers L1-L7: unit, functional, end-to-end kernel acceptance, model walks, and build checks.
if(MSVC)
    set(test_definitions _CRT_SECURE_NO_WARNINGS)
endif()

function(core_test name source label)
    add_executable(${name} ${source})
    target_compile_definitions(${name} PRIVATE ${test_definitions})
    target_link_libraries(${name} PRIVATE nexus_core_supervisor)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${core_warnings})
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/${name})
    file(MAKE_DIRECTORY ${dir})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${dir})
    set_tests_properties(${name} PROPERTIES LABELS ${label} TIMEOUT 60)
endfunction()

core_test(core_durable_test durable_test.cpp unit)
core_test(core_lock_test lock_test.cpp unit)
core_test(core_process_test process_test.cpp functional)
core_test(core_local_test local_test.cpp functional)
core_test(core_boot_test boot_test.cpp unit)
core_test(core_launch_test launch_test.cpp functional)
core_test(core_record_test record_test.cpp unit)
target_include_directories(core_record_test PRIVATE ${PROJECT_SOURCE_DIR}/gen ${CMAKE_CURRENT_SOURCE_DIR}/record_next/gen)
core_test(core_crypto_test crypto_test.cpp unit)
core_test(core_link_test link_test.cpp functional)
core_test(core_held_test held_test.cpp functional)
core_test(core_supervisor_test supervisor_test.cpp unit)
core_test(core_supervisor_functional_test supervisor_functional_test.cpp functional)
core_test(core_kernel_acceptance_test kernel_acceptance_test.cpp functional)
core_test(core_rescue_test rescue_test.cpp unit)
target_link_libraries(core_rescue_test PRIVATE nexus_core_rescue)
target_compile_options(core_rescue_test PRIVATE ${core_rescue_warnings})

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(core_local_test PRIVATE Threads::Threads)
target_link_libraries(core_link_test PRIVATE Threads::Threads)
target_link_libraries(core_kernel_acceptance_test PRIVATE Threads::Threads)

add_library(core_bearssl_abi_check STATIC bearssl_abi_check.c)
target_include_directories(core_bearssl_abi_check PRIVATE
    ${PROJECT_SOURCE_DIR}/vendor/bearssl/inc
    ${PROJECT_SOURCE_DIR}/vendor/bearssl/src)
target_compile_definitions(core_bearssl_abi_check PRIVATE BR_LE_UNALIGNED=0 BR_BE_UNALIGNED=0)
if(MSVC)
    target_compile_options(core_bearssl_abi_check PRIVATE /W2)
else()
    target_compile_options(core_bearssl_abi_check PRIVATE -Wall -Wextra)
endif()
target_link_libraries(core_bearssl_abi_check PRIVATE nexus_core_bearssl)
target_link_libraries(core_crypto_test PRIVATE nexus_core_crypto core_bearssl_abi_check Threads::Threads)

add_executable(core_interface_test interface_test.cpp)
target_compile_definitions(core_interface_test PRIVATE ${test_definitions})
target_link_libraries(core_interface_test PRIVATE nexus_core_supervisor Threads::Threads)
target_include_directories(core_interface_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(core_interface_test PRIVATE ${core_warnings})
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
add_test(NAME core_interface_unit_test COMMAND core_interface_test unit
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
add_test(NAME core_interface_test COMMAND core_interface_test functional
         WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/run/core_interface_test)
set_tests_properties(core_interface_unit_test PROPERTIES LABELS unit TIMEOUT 60)
set_tests_properties(core_interface_test PROPERTIES LABELS functional TIMEOUT 60)

# The model walks (core/models runs them).
foreach(walk lock_walk durable_walk reap_walk boot_walk record_walk link_walk held_walk interface_walk supervisor_walk rescue_walk)
    add_executable(core_${walk} ${walk}.cpp)
    target_compile_definitions(core_${walk} PRIVATE ${test_definitions})
    target_link_libraries(core_${walk} PRIVATE nexus_core_supervisor)
    target_include_directories(core_${walk} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(core_${walk} PRIVATE ${core_warnings})
endforeach()
target_include_directories(core_record_walk PRIVATE ${PROJECT_SOURCE_DIR}/gen ${CMAKE_CURRENT_SOURCE_DIR}/record_next/gen)
target_link_libraries(core_rescue_walk PRIVATE nexus_core_rescue)
target_compile_options(core_rescue_walk PRIVATE ${core_rescue_warnings})

if(NEXUS_CORE_FUZZER)
    add_executable(fuzz_rescue_vt fuzz_rescue_vt.cpp)
    target_link_libraries(fuzz_rescue_vt PRIVATE nexus_core_rescue -fsanitize=fuzzer,address,undefined)
    target_compile_options(fuzz_rescue_vt PRIVATE -g -O1 -fsanitize=fuzzer,address,undefined ${core_rescue_warnings})
endif()

# Check tests.
set(expect ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
function(core_check_test name expect_text)
    string(REPLACE ";" "|" command "${ARGN}")
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DEXPECT=${expect_text}" -P ${expect})
    set_tests_properties(${name} PROPERTIES LABELS check)
endfunction()
set(size ${PROJECT_SOURCE_DIR}/cmake/core_size.cmake)
set(inputs ${PROJECT_SOURCE_DIR}/cmake/core_inputs_check.cmake)
core_check_test(core_size_planted "past its budget of 10" ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DBUDGET=10 -P ${size})
core_check_test(core_size_planted_row "past its row of 10" ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DROWS=boot=10 -P ${size})
core_check_test(core_size_planted_record_row "past its row of 10" ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DROWS=record=10 -P ${size})
core_check_test(core_size_planted_empty_row "counted no line" ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DROWS=nosuchlayer=10 -P ${size})
core_check_test(core_inputs_planted_prax "core links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=${core_platform} -DLIBRARIES=libc.so.6,libprax.so -P ${inputs})
core_check_test(core_inputs_planted_other "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libssl.so.3 -P ${inputs})
core_check_test(core_inputs_planted_empty "found no library"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES= -P ${inputs})
add_test(NAME core_size_counts COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/size_fixture -DEXPECT=7 -P ${size})
core_check_test(core_inputs_planted_san "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libasan.so.8 -P ${inputs})
core_check_test(core_inputs_planted_san_apple "not on core's list"
    ${CMAKE_COMMAND} -DPLATFORM=apple -DLIBRARIES=/usr/lib/libSystem.B.dylib,@rpath/libclang_rt.asan_osx_dynamic.dylib -P ${inputs})
core_check_test(core_inputs_planted_prax_san "core links no Prax"
    ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libprax.so -P ${inputs})
add_test(NAME core_inputs_allowed COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux
    -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6 -P ${inputs})
add_test(NAME core_inputs_allowed_san_linux COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON
    -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6,libasan.so.8,libubsan.so.1,libtsan.so.2,libresolv.so.2 -P ${inputs})
add_test(NAME core_inputs_allowed_san_apple COMMAND ${CMAKE_COMMAND} -DPLATFORM=apple -DSANITIZED=ON
    -DLIBRARIES=/usr/lib/libSystem.B.dylib,/usr/lib/libc++.1.dylib,@rpath/libclang_rt.asan_osx_dynamic.dylib,@rpath/libclang_rt.tsan_osx_dynamic.dylib -P ${inputs})
add_test(NAME core_inputs_allowed_windows COMMAND ${CMAKE_COMMAND} -DPLATFORM=windows
    -DLIBRARIES=kernel32.dll,advapi32.dll,ws2_32.dll -P ${inputs})
set_tests_properties(core_size_counts core_inputs_allowed core_inputs_allowed_san_linux core_inputs_allowed_san_apple core_inputs_allowed_windows
    PROPERTIES LABELS check)

set(planted_gen --build-generator "${CMAKE_GENERATOR}")
if(CMAKE_GENERATOR_PLATFORM)
    list(APPEND planted_gen --build-generator-platform "${CMAKE_GENERATOR_PLATFORM}")
endif()
if(CMAKE_GENERATOR_TOOLSET)
    list(APPEND planted_gen --build-generator-toolset "${CMAKE_GENERATOR_TOOLSET}")
endif()
if(CMAKE_CONFIGURATION_TYPES)
    list(APPEND planted_gen --build-config Release)
endif()
set(planted_opts "-DCORE_ROOT=${PROJECT_SOURCE_DIR}")
if(NOT MSVC AND CMAKE_CXX_COMPILER)
    list(APPEND planted_opts "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}")
endif()
if(CMAKE_OSX_SYSROOT)
    list(APPEND planted_opts "-DCMAKE_OSX_SYSROOT=${CMAKE_OSX_SYSROOT}")
endif()
core_check_test(core_rescue_nodiscard_planted "nodiscard"
    ${CMAKE_CTEST_COMMAND} --build-and-test "${CMAKE_CURRENT_SOURCE_DIR}/planted_rescue"
    "${CMAKE_CURRENT_BINARY_DIR}/planted_nodiscard" ${planted_gen}
    --build-target planted --build-options ${planted_opts} -DCHECK_MODE=nodiscard)
core_check_test(core_rescue_switch_enum_planted "handled"
    ${CMAKE_CTEST_COMMAND} --build-and-test "${CMAKE_CURRENT_SOURCE_DIR}/planted_rescue"
    "${CMAKE_CURRENT_BINARY_DIR}/planted_switch_enum" ${planted_gen}
    --build-target planted --build-options ${planted_opts} -DCHECK_MODE=switch_enum)
