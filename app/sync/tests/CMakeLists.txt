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

add_executable(app_sync_blob_walk blob_resolve_walk.cpp)
target_compile_definitions(app_sync_blob_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_blob_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_blob_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_upload_walk upload_walk.cpp)
target_compile_definitions(app_sync_upload_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_upload_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_upload_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_unsent_file_walk unsent_file_walk.cpp)
target_compile_definitions(app_sync_unsent_file_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_unsent_file_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_unsent_file_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_ai_readiness_walk ai_readiness_walk.cpp)
target_compile_definitions(app_sync_ai_readiness_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_ai_readiness_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_ai_readiness_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_attention_walk attention_walk.cpp)
target_compile_definitions(app_sync_attention_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_attention_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_attention_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_attention_test attention_test.cpp)
target_compile_definitions(app_sync_attention_test PRIVATE ${test_defs})
target_link_libraries(app_sync_attention_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_attention_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_attention_test COMMAND app_sync_attention_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_attention_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_ai_info_test ai_info_test.cpp)
target_compile_definitions(app_sync_ai_info_test PRIVATE ${test_defs})
target_link_libraries(app_sync_ai_info_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_ai_info_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_ai_info_test COMMAND app_sync_ai_info_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_ai_info_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_link_heard_walk link_heard_walk.cpp)
target_compile_definitions(app_sync_link_heard_walk PRIVATE ${test_defs})
target_link_libraries(app_sync_link_heard_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_link_heard_walk PRIVATE ${app_sync_warnings})

# When a silent server counts as lost, and the question the window asks it (link_heard.h).
add_executable(app_sync_link_heard_test link_heard_test.cpp)
target_compile_definitions(app_sync_link_heard_test PRIVATE ${test_defs})
target_link_libraries(app_sync_link_heard_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_link_heard_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_link_heard_test COMMAND app_sync_link_heard_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_link_heard_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_dst sync_dst_test.cpp)
target_compile_definitions(app_sync_dst PRIVATE ${test_defs})
target_link_libraries(app_sync_dst PRIVATE nexus_app_sync Threads::Threads)
target_compile_options(app_sync_dst PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_dst COMMAND app_sync_dst --seeds 10000 WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_dst PROPERTIES LABELS dst TIMEOUT 60)

add_executable(app_sync_wire_fuzz_smoke sync_wire_fuzz.cpp)
target_compile_definitions(app_sync_wire_fuzz_smoke PRIVATE ${test_defs})
target_link_libraries(app_sync_wire_fuzz_smoke PRIVATE nexus_app_sync)
target_compile_options(app_sync_wire_fuzz_smoke PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_wire_fuzz_smoke COMMAND app_sync_wire_fuzz_smoke WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_wire_fuzz_smoke PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_cursor_fuzz_smoke sync_cursor_fuzz.cpp)
target_compile_definitions(app_sync_cursor_fuzz_smoke PRIVATE ${test_defs})
target_link_libraries(app_sync_cursor_fuzz_smoke PRIVATE nexus_app_sync)
target_compile_options(app_sync_cursor_fuzz_smoke PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_cursor_fuzz_smoke COMMAND app_sync_cursor_fuzz_smoke WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_cursor_fuzz_smoke PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_bench sync_bench.cpp)
target_compile_definitions(app_sync_bench PRIVATE ${test_defs})
target_link_libraries(app_sync_bench PRIVATE nexus_app_sync)
target_compile_options(app_sync_bench PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_bench COMMAND app_sync_bench --iters 100000 WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_bench PROPERTIES LABELS bench TIMEOUT 60)

add_executable(app_sync_session_action_test session_action_test.cpp)
target_compile_definitions(app_sync_session_action_test PRIVATE ${test_defs})
target_link_libraries(app_sync_session_action_test PRIVATE nexus_app_sync Threads::Threads)
target_compile_options(app_sync_session_action_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_session_action COMMAND app_sync_session_action_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_session_action PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_prompt_outbox_test prompt_outbox_test.cpp)
target_compile_definitions(app_sync_prompt_outbox_test PRIVATE ${test_defs})
target_link_libraries(app_sync_prompt_outbox_test PRIVATE nexus_app_sync Threads::Threads)
target_compile_options(app_sync_prompt_outbox_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_prompt_outbox_test COMMAND app_sync_prompt_outbox_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_prompt_outbox_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)

add_executable(app_sync_include_order_test
    include_order_test.cpp
    include_order_session_cursor_first.cpp
    include_order_sync_first.cpp
    include_order_prompt_outbox_standalone.cpp
)
target_compile_definitions(app_sync_include_order_test PRIVATE ${test_defs})
target_link_libraries(app_sync_include_order_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_include_order_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_include_order_test COMMAND app_sync_include_order_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_include_order_test PROPERTIES LABELS unit TIMEOUT 60)

add_executable(app_sync_wire_adversarial_test sync_wire_adversarial_test.cpp)
target_compile_definitions(app_sync_wire_adversarial_test PRIVATE ${test_defs})
target_link_libraries(app_sync_wire_adversarial_test PRIVATE nexus_app_sync Threads::Threads)
target_compile_options(app_sync_wire_adversarial_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_wire_adversarial_test COMMAND app_sync_wire_adversarial_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_wire_adversarial_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)
add_executable(app_sync_outbox_adversarial_test prompt_outbox_adversarial_test.cpp)
target_compile_definitions(app_sync_outbox_adversarial_test PRIVATE ${test_defs})
target_link_libraries(app_sync_outbox_adversarial_test PRIVATE nexus_app_sync Threads::Threads)
target_compile_options(app_sync_outbox_adversarial_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_outbox_adversarial_test COMMAND app_sync_outbox_adversarial_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_outbox_adversarial_test PROPERTIES LABELS "unit;functional" TIMEOUT 60)

# Row 3.7: what one transcript change writes to the store and sends to a window (the 100,000-entry
# size runs by hand: app_sync_transcript_append_bench with no arguments).
add_executable(app_sync_transcript_append_bench transcript_append_bench.cpp)
target_compile_definitions(app_sync_transcript_append_bench PRIVATE ${test_defs})
target_link_libraries(app_sync_transcript_append_bench PRIVATE nexus_app_sync)
target_compile_options(app_sync_transcript_append_bench PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_transcript_append_bench COMMAND app_sync_transcript_append_bench --max 1000
         WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_transcript_append_bench PROPERTIES LABELS bench TIMEOUT 60
                     PASS_REGULAR_EXPRESSION "TRANSCRIPT BENCH OK")

add_executable(app_sync_transcript_log_test transcript_log_test.cpp)
target_compile_definitions(app_sync_transcript_log_test PRIVATE ${test_defs})
target_link_libraries(app_sync_transcript_log_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_transcript_log_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_transcript_log_test COMMAND app_sync_transcript_log_test WORKING_DIRECTORY ${run_dir})
set_tests_properties(app_sync_transcript_log_test PROPERTIES LABELS unit TIMEOUT 60)

# The walk for app/sync/models/AppTranscriptTrace.tla (run by the model checks).
add_executable(app_transcript_walk transcript_walk.cpp)
target_compile_definitions(app_transcript_walk PRIVATE ${test_defs})
target_link_libraries(app_transcript_walk PRIVATE nexus_app_sync)
target_compile_options(app_transcript_walk PRIVATE ${app_sync_warnings})

# The walk for app/sync/models/AppTranscriptGrowthTrace.tla.
add_executable(app_transcript_growth_walk transcript_growth_walk.cpp)
target_compile_definitions(app_transcript_growth_walk PRIVATE ${test_defs})
target_link_libraries(app_transcript_growth_walk PRIVATE nexus_app_sync)
target_compile_options(app_transcript_growth_walk PRIVATE ${app_sync_warnings})

# The walk for app/sync/models/AppTranscriptHistoryTrace.tla.
add_executable(app_transcript_history_walk transcript_history_walk.cpp)
target_compile_definitions(app_transcript_history_walk PRIVATE ${test_defs})
target_link_libraries(app_transcript_history_walk PRIVATE nexus_app_sync)
target_compile_options(app_transcript_history_walk PRIVATE ${app_sync_warnings})

# When the window's link asks its server for a session again (redial.h), carried from v1.
add_executable(app_sync_redial_test redial_test.cpp)
target_link_libraries(app_sync_redial_test PRIVATE nexus_app_sync)
target_compile_options(app_sync_redial_test PRIVATE ${app_sync_warnings})
add_test(NAME app_sync_redial_test COMMAND app_sync_redial_test)
set_tests_properties(app_sync_redial_test PROPERTIES LABELS unit TIMEOUT 30)
add_executable(app_sync_reconnect_walk reconnect_walk.cpp)
target_link_libraries(app_sync_reconnect_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_reconnect_walk PRIVATE ${app_sync_warnings})

add_executable(app_sync_window_claim_walk window_claim_walk.cpp)
target_link_libraries(app_sync_window_claim_walk PRIVATE nexus_app_sync)
target_compile_options(app_sync_window_claim_walk PRIVATE ${app_sync_warnings})
