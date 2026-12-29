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
vault_test(redactor_stream_swallow_test redactor_stream_swallow_test.cpp unit)
vault_test(redactor_pem_indent_test redactor_pem_indent_test.cpp unit)
vault_test(redactor_bearer_whitespace_test redactor_bearer_whitespace_test.cpp unit)
vault_test(redactor_stream_cuts_test redactor_stream_cuts_test.cpp unit)
vault_test(redactor_encoded_forms_test redactor_encoded_forms_test.cpp unit)
# One binary, one test per form, so the long reads run side by side.
add_executable(redactor_stream_forms_test redactor_stream_forms_test.cpp)
target_compile_definitions(redactor_stream_forms_test PRIVATE ${test_definitions})
target_link_libraries(redactor_stream_forms_test PRIVATE nexus_app_vault)
target_include_directories(redactor_stream_forms_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(redactor_stream_forms_test PRIVATE ${vault_warnings})
set(forms_dir ${CMAKE_CURRENT_BINARY_DIR}/run/redactor_stream_forms_test)
file(MAKE_DIRECTORY ${forms_dir})
foreach(form token token_run password url encoded pem certificate)
    add_test(NAME redactor_stream_forms_${form}
             COMMAND redactor_stream_forms_test ${form}
             WORKING_DIRECTORY ${forms_dir})
    set_tests_properties(redactor_stream_forms_${form} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()
include(${CMAKE_CURRENT_LIST_DIR}/../../../core/cmake/test_parts.cmake)
add_executable(vault_wrap_test vault_wrap_test.cpp)
target_compile_definitions(vault_wrap_test PRIVATE ${test_definitions})
target_link_libraries(vault_wrap_test PRIVATE nexus_app_vault nexus_app_vault_platform)
target_include_directories(vault_wrap_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(vault_wrap_test PRIVATE ${vault_warnings})
# failure_at_each_step_resumes is slow in itself: 28 rounds, each with a vault of its own on the disk (each of the pass's
# 14 writes, failed before its rename and after it).
set(vault_wrap_rest marker_round_trip_and_malformed,file_store,resolve_wrap_location,unreadable_seat_key_marks_only_that_seat,wrapped_vault_keeps_the_mas_owner_rule,load_without_recover_changes_nothing)
if(NOT WIN32)
    string(APPEND vault_wrap_rest ,server_store_follows_env,key_is_durable_before_the_marker_names_it)
endif()
test_in_parts(vault_wrap_test LABEL unit TIMEOUT 60 PARTS
    steps=failure_at_each_step_resumes
    keys=fresh_vault_writes_only_wrapped_keys,first_open_migrates_plaintext_keys,old_plaintext_key_put_back_opens_nothing,missing_wrapping_key_is_refused_never_regenerated,wrong_key_and_unreadable_store_are_refused,lost_marker_over_wrapped_keys_is_refused,unwrapped_open_of_wrapped_vault_refuses,wrapped_key_is_bound_to_its_seat
    seats=staged_key_that_cannot_be_read_is_kept,seat_file_that_does_not_open_waits,rekey_writes_wrapped_key,${vault_wrap_rest})
# Reaches the real login keychain (a test service of its own, removed after): functional, never a unit test, and
# registered only when asked for, on a Mac in a person's unlocked login session (a CI runner's keychain is not).
option(NEXUS_VAULT_KEYCHAIN_TESTS "Register the macOS keychain functional test of the vault's wrapping-key store" OFF)
if(APPLE AND NEXUS_VAULT_KEYCHAIN_TESTS)
    vault_test(vault_keychain_functional_test vault_keychain_functional_test.cpp functional)
    target_link_libraries(vault_keychain_functional_test PRIVATE nexus_app_vault_platform)
endif()
find_package(Threads REQUIRED)
target_link_libraries(vault_unit_test PRIVATE Threads::Threads)

add_executable(vault_walk vault_walk.cpp)
target_compile_definitions(vault_walk PRIVATE ${test_definitions})
target_link_libraries(vault_walk PRIVATE nexus_app_vault)
target_include_directories(vault_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(vault_walk PRIVATE ${vault_warnings})

add_executable(vault_fuzz_corpus_test fuzz_corpus_test.cpp)
target_link_libraries(vault_fuzz_corpus_test PRIVATE nexus_app_vault)
target_include_directories(vault_fuzz_corpus_test PRIVATE ${PROJECT_SOURCE_DIR}/fuzz ${PROJECT_SOURCE_DIR}/include)
target_compile_definitions(vault_fuzz_corpus_test PRIVATE
    ${test_definitions}
    NEXUS_VAULT_FUZZ_CORPUS_DIR="${PROJECT_SOURCE_DIR}/tests/fuzz_corpus")
target_compile_options(vault_fuzz_corpus_test PRIVATE ${vault_warnings})
add_test(NAME vault_fuzz_corpus_test COMMAND vault_fuzz_corpus_test)
set_tests_properties(vault_fuzz_corpus_test PROPERTIES LABELS check TIMEOUT 30)

add_executable(vault_wrap_walk vault_wrap_walk.cpp)
target_compile_definitions(vault_wrap_walk PRIVATE ${test_definitions})
target_link_libraries(vault_wrap_walk PRIVATE nexus_app_vault)
target_include_directories(vault_wrap_walk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_options(vault_wrap_walk PRIVATE ${vault_warnings})
set(wrap_walk_smoke_dir ${CMAKE_CURRENT_BINARY_DIR}/run/vault_wrap_walk_smoke)
file(MAKE_DIRECTORY ${wrap_walk_smoke_dir})
add_test(NAME vault_wrap_walk_smoke
         COMMAND vault_wrap_walk 1 200 ${wrap_walk_smoke_dir}/VaultWrapTraceData.tla
         WORKING_DIRECTORY ${wrap_walk_smoke_dir})
set_tests_properties(vault_wrap_walk_smoke PROPERTIES LABELS unit TIMEOUT 60)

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

set(inputs_script ${PROJECT_SOURCE_DIR}/cmake/vault_inputs_check.cmake)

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

add_test(NAME vault_inputs_allowed COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DLIBRARIES=libc.so.6,libstdc++.so.6,libm.so.6 -P ${inputs_script})
add_test(NAME vault_inputs_planted_sanitized COMMAND ${CMAKE_COMMAND} -DPLATFORM=linux -DSANITIZED=ON -DLIBRARIES=libc.so.6,libasan.so.8,libubsan.so.1 -P ${inputs_script})
set_tests_properties(vault_inputs_allowed vault_inputs_planted_sanitized PROPERTIES LABELS check)

add_library(vault_nodiscard_planted_obj OBJECT EXCLUDE_FROM_ALL planted_nodiscard.cpp)
target_include_directories(vault_nodiscard_planted_obj PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_options(vault_nodiscard_planted_obj PRIVATE ${vault_warnings})
target_compile_features(vault_nodiscard_planted_obj PRIVATE cxx_std_17)

add_library(vault_switch_enum_planted_obj OBJECT EXCLUDE_FROM_ALL planted_switch_enum.cpp)
target_include_directories(vault_switch_enum_planted_obj PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_compile_options(vault_switch_enum_planted_obj PRIVATE ${vault_warnings})
target_compile_features(vault_switch_enum_planted_obj PRIVATE cxx_std_17)

set(vault_planted_config_arg)
if(CMAKE_CONFIGURATION_TYPES)
    set(vault_planted_config_arg --config $<CONFIG>)
endif()
set(vault_expect_switch_msg "switch-enum")
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(vault_expect_switch_msg "C4061")
endif()
vault_check_test(vault_nodiscard_planted "nodiscard"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target vault_nodiscard_planted_obj ${vault_planted_config_arg})
vault_check_test(vault_switch_enum_planted "${vault_expect_switch_msg}"
    ${CMAKE_COMMAND} --build ${CMAKE_BINARY_DIR} --target vault_switch_enum_planted_obj ${vault_planted_config_arg})
# One lock for every test that builds inside the build directory: core/tests/CMakeLists.txt says why.
set_tests_properties(vault_nodiscard_planted vault_switch_enum_planted PROPERTIES RESOURCE_LOCK nexus_build_dir)
