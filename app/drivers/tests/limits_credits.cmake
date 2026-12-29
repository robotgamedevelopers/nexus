# Usage limits as in v1.0.80 (roadmap 2.8, t-sp-limits-credits): limits_credits_test.cpp, one test per v1 case.
# Included from this directory's CMakeLists.txt inside if(APP_DRIVERS_TESTS).
#
# A case v2 does not meet yet is marked expected to fail, with its reason: it passes only on the line
# `LIMITS <case> V1-NOT-MET`, which the test prints only when its setup ran, every check before the one its reason
# names held, and that one check (V1_EXPECTED) failed. A broken setup or any other failed check prints no such line
# and stays red; so does a sanitizer report after the line; and so does a case that now meets v1: take its mark off
# (and its reason) in the pull request that makes it pass.

add_executable(app_drivers_limits_credits_test limits_credits_test.cpp)
target_link_libraries(app_drivers_limits_credits_test PRIVATE nexus_app_drivers)
target_compile_options(app_drivers_limits_credits_test PRIVATE ${app_drivers_test_warnings})

set(app_drivers_limits_credits_cases
    held_peer_waits_for_reset
    held_wake_waits_for_reset
    held_person_prompt_goes
    reset_kept_by_check_without_time
    reset_lifts_hold_bubble_stays
    kept_wake_goes_at_reset
    kept_wake_leaves_the_summary
    held_peer_goes_after_reset
    person_prompt_goes_past_held_wake
    limit_wake_owed_only_with_a_reset
    person_prompt_drops_the_limit_go_on
    held_peer_steer_waits_for_reset
    account_switch_lifts_hold
    same_reset_wakes_once
    limit_without_turn_owes_no_go_on
    no_reset_peer_is_the_check
    no_reset_wake_is_the_check
    no_reset_person_prompt_goes
    answer_on_account_lifts_sibling
    answer_leaves_a_siblings_stated_wait
    usage_with_room_lifts_the_account
    quota_reading_never_lifts_out
    quota_at_100_is_not_out
    codex_snapshot_one_window_out_stays_out
    codex_snapshot_with_credits_never_lifts_out
    restart_keeps_the_hold
    throttle_holds_others_not_person
    limit_with_fallback_is_out
    down_out_fallback_person_prompt_goes
    admin_start_refused_while_out
    out_shows_idle_not_down
    codex_limit_reset_from_snapshot
    claude_rejected_event_alone_is_no_limit)

foreach(case IN LISTS app_drivers_limits_credits_cases)
    add_test(NAME app_drivers_limits_${case} COMMAND app_drivers_limits_credits_test ${case})
    set_tests_properties(app_drivers_limits_${case} PROPERTIES LABELS unit TIMEOUT 60)
endforeach()

# case, then why v2 does not meet v1 there today (file and line on v2 at the head these tests were written on). A
# reason holds no semicolon: CMake would cut the entry there.
set(app_drivers_limits_credits_expected_fail)

foreach(entry IN LISTS app_drivers_limits_credits_expected_fail)
    string(FIND "${entry}" "|" bar)
    string(SUBSTRING "${entry}" 0 ${bar} case)
    if(NOT case IN_LIST app_drivers_limits_credits_cases)
        message(FATAL_ERROR "limits_credits.cmake: ${case} is marked expected to fail but is no case")
    endif()
    set_tests_properties(app_drivers_limits_${case} PROPERTIES
        LABELS "unit;expected-fail"
        PASS_REGULAR_EXPRESSION "LIMITS ${case} V1-NOT-MET"
        FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error:")
endforeach()
