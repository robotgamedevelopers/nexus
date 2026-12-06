if(MSVC)
    set(test_definitions _CRT_SECURE_NO_WARNINGS)
endif()

function(vault_test name source label)
    add_executable(${name} ${source})
    target_compile_definitions(${name} PRIVATE ${test_definitions})
    target_link_libraries(${name} PRIVATE nexus_app_vault)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_compile_options(${name} PRIVATE ${vault_warnings})
    set(dir ${CMAKE_CURRENT_BINARY_DIR}/run/${name})
    file(MAKE_DIRECTORY ${dir})
    add_test(NAME ${name} COMMAND ${name} WORKING_DIRECTORY ${dir})
    set_tests_properties(${name} PROPERTIES LABELS ${label} TIMEOUT 60)
endfunction()

vault_test(vault_unit_test vault_test.cpp unit)
find_package(Threads REQUIRED)
target_link_libraries(vault_unit_test PRIVATE Threads::Threads)

add_executable(vault_walk vault_walk.cpp)
target_compile_definitions(vault_walk PRIVATE ${test_definitions})
target_link_libraries(vault_walk PRIVATE nexus_app_vault)
target_include_directories(vault_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(vault_walk PRIVATE ${vault_warnings})

# Verify trace walk builds & passes sanity check even when NEXUS_VAULT_MODELS is OFF.
set(walk_smoke_dir ${CMAKE_CURRENT_BINARY_DIR}/run/vault_walk_smoke)
file(MAKE_DIRECTORY ${walk_smoke_dir})
add_test(NAME vault_walk_smoke
         COMMAND vault_walk 1 300 ${walk_smoke_dir}/AppVaultTraceData.tla
         WORKING_DIRECTORY ${walk_smoke_dir})
set_tests_properties(vault_walk_smoke PROPERTIES LABELS unit TIMEOUT 30)

set(expect ${CMAKE_CURRENT_SOURCE_DIR}/expect_refusal.cmake)
function(vault_check_test name expect_text)
    string(REPLACE ";" "|" command "${ARGN}")
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DCOMMAND=${command}" "-DEXPECT=${expect_text}" -P ${expect})
    set_tests_properties(${name} PROPERTIES LABELS check)
endfunction()

set(size_script ${PROJECT_SOURCE_DIR}/cmake/vault_size.cmake)
set(inputs_script ${PROJECT_SOURCE_DIR}/cmake/vault_inputs_check.cmake)

vault_check_test(vault_size_planted "exceeds budget 10"
                 ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR} -DBUDGET=10 -P ${size_script})
vault_check_test(vault_inputs_planted_prax "links no Prax"
                 ${CMAKE_COMMAND} -DPLATFORM=${vault_platform} -DLIBRARIES=libc.so.6,libprax.so -P ${inputs_script})
vault_check_test(vault_inputs_planted_ssl "forbidden library"
                 ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libssl.so.3 -P ${inputs_script})
vault_check_test(vault_inputs_planted_empty "found no library"
                 ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES= -P ${inputs_script})
vault_check_test(vault_inputs_planted_asan_requires_flag "forbidden library"
                 ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libasan.so.8 -P ${inputs_script})
vault_check_test(vault_inputs_planted_sanitized_refuses_ssl "forbidden library"
                 ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libssl.so.3 -P ${inputs_script})

add_test(NAME vault_size_counts COMMAND ${CMAKE_COMMAND} -DROOT=${CMAKE_CURRENT_SOURCE_DIR}/size_fixture -DEXPECT=5 -P ${size_script})
add_test(NAME vault_inputs_allowed COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6 -P ${inputs_script})
add_test(NAME vault_inputs_planted_sanitized COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libubsan.so.1 -P ${inputs_script})
set_tests_properties(vault_size_counts vault_inputs_allowed vault_inputs_planted_sanitized PROPERTIES LABELS check)
