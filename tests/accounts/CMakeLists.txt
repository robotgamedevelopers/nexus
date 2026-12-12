# Tests of the accounts and AIs (src/accounts) and the hub's decisions about them (src/sync/hub.h), with three
# labels:
#   unit           accounts_test: the files' layout, every refusal with its line, the version rule, the consistency
#                  rules, the accounts the server picks, and the hub's actions, sets, creates, reloads and rotations;
#                  logic only
#   model          TLC: Accounts.tla, its reversed witnesses, and the code's walks (accounts_walk) checked against it.
#                  Needs TLA2TOOLS_JAR and java.
#   functional     accounts_functional_config_repo: the config repository over real git, in a directory of its own
#   model_nightly  TLC: Accounts.tla on its largest instance

set(warnings ${NEXUS_WARNINGS})

add_executable(accounts_test accounts_test.cpp)
target_link_libraries(accounts_test PRIVATE nexus_sync)
target_compile_options(accounts_test PRIVATE ${warnings})
target_include_directories(accounts_test PRIVATE ${CMAKE_SOURCE_DIR}/tests)
# The shared refusal cases (tests/policy/refusal_cases.json): way_out answers the way out's words (src/accounts/way_out.h).
target_compile_definitions(accounts_test PRIVATE NEXUS_REFUSAL_CASES="${CMAKE_SOURCE_DIR}/tests/policy/refusal_cases.json")

add_dependencies(model_checks accounts_test)

# The walk TLC checks, on Linux and macOS only (NEXUS_SERVER_PARTS in CMakeLists.txt).
if(NEXUS_SERVER_PARTS)
    add_executable(accounts_walk accounts_walk.cpp credit_handoff_trace.cpp)
    target_link_libraries(accounts_walk PRIVATE nexus_sync)
    target_compile_options(accounts_walk PRIVATE ${warnings})
    add_dependencies(model_checks accounts_walk)
endif()

foreach(group layout refusals versions consistency picks hub_actions hub_mock hub_unnamed_ais hub_primary_name hub_reload_rotate hub_auto_subscriptions hub_store_fails
              hub_adopt_defaults hub_probe instances hub_instances limits keeps_out hub_ais ais_cap retire_at_idle memory one_home no_memory max_subagents
              way_out)
    add_test(NAME accounts_unit_${group} COMMAND accounts_test ${group})
    set_tests_properties(accounts_unit_${group} PROPERTIES LABELS unit TIMEOUT 30)
endforeach()

# TLC (tlc_test is tests/model's): Accounts.tla, all properties (states and times on two workers on a Linux bench).
# MCAccounts.cfg covers two providers, two accounts, two AIs and two sessions. Permuting the two AI names
# leaves each safety property unchanged (150,704 distinct states, 22 s on eight workers on an M-series Mac).
# It runs alone in its CI shard, capped at 80 s. The nightly three-account instance is capped at 15 min.
tlc_test(tlc_accounts       MCAccounts MCAccounts.cfg      pass WORKERS 8 SHARD)
tlc_test(tlc_accounts_policy MCAccounts MCAccountsPolicy.cfg pass WORKERS 2)
tlc_test(tlc_accounts_three MCAccounts MCAccountsThree.cfg pass WORKERS 8 NIGHTLY CAP 900)
# MCAccountsInstances.cfg: one account, two AIs, two instance names, two sessions: the instances' rules.
tlc_test(tlc_accounts_instances MCAccounts MCAccountsInstances.cfg pass WORKERS 4 NIGHTLY)
# MCAccountsLimit.cfg: one AI, two accounts of one provider, two sessions, every limit and billing, and drivers that
# start and end: the limit's rules (docs/accounts.md, "limit") beside every other operation (29,175 distinct states,
# 6 s on four workers on a loaded Mac, 2026-11-15).
tlc_test(tlc_accounts_limit MCAccounts MCAccountsLimit.cfg pass WORKERS 4 NIGHTLY)

# One unfinished turn: signed-in subscription order, explicit pins, finite exhaustion and transcript continuity.
tlc_test(tlc_accounts_credit_handoff CreditHandoff CreditHandoff.cfg pass)
tlc_test(tlc_accounts_credit_meter_rejected CreditHandoff WCreditMeter.cfg invariant PROPERTY NoPrematureStop)
tlc_test(tlc_accounts_credit_bounce_rejected CreditHandoff WCreditBounce.cfg invariant PROPERTY NeverReturn)
tlc_test(tlc_accounts_credit_pin_rejected CreditHandoff WCreditIgnorePin.cfg invariant PROPERTY PinHolds)
tlc_test(tlc_accounts_credit_duplicate_rejected CreditHandoff WCreditDuplicate.cfg invariant PROPERTY WorkIntact)
foreach(mode auto pin)
    tlc_test(tlc_accounts_credit_trace_${mode} CreditHandoffTrace CreditHandoffTrace.cfg pass CREDITMODE ${mode})
endforeach()

tlc_test(tlc_accounts_model_limit_choice LimitChoice LimitChoice.cfg pass)
tlc_test(tlc_accounts_model_limit_unapproved_rejected LimitChoice WLimitNoApproval.cfg invariant PROPERTY ChosenOnce)
foreach(mode account model)
    tlc_test(tlc_accounts_model_limit_trace_${mode} LimitChoiceTrace LimitChoiceTrace.cfg pass CREDITMODE fable-${mode})
endforeach()

# Reversed witnesses: each broken variant must be rejected by the property named.
tlc_test(tlc_accounts_witness_remove_stays       WAccRemoveStays       WAccRemoveStays.cfg       invariant
         PROPERTY SessionLinked)
tlc_test(tlc_accounts_witness_unlink_silent      WAccUnlinkSilent      WAccUnlinkSilent.cfg      action
         PROPERTY MovedIsTold)
tlc_test(tlc_accounts_witness_unlink_keeps_default WAccUnlinkKeepsDefault WAccUnlinkKeepsDefault.cfg invariant
         PROPERTY DefaultLinked)
tlc_test(tlc_accounts_witness_rotate_any         WAccRotateAny         WAccRotateAny.cfg         action
         PROPERTY ServerPicksSignedIn)
tlc_test(tlc_accounts_witness_set_unlinked       WAccSetUnlinked       WAccSetUnlinked.cfg       invariant
         PROPERTY SessionLinked)
tlc_test(tlc_accounts_witness_cross_keeps_harness WAccCrossKeepsHarness WAccCrossKeepsHarness.cfg invariant
         PROPERTY HarnessMatches)
tlc_test(tlc_accounts_witness_rotate_stays       WAccRotateStays       WAccRotateStays.cfg       action
         PROPERTY RotateMoves)
tlc_test(tlc_accounts_witness_create_copies_foreign WAccCreateCopiesForeign WAccCreateCopiesForeign.cfg invariant
         PROPERTY SessionLinked)
tlc_test(tlc_accounts_witness_remove_keeps_links WAccRemoveKeepsLinks  WAccRemoveKeepsLinks.cfg  invariant
         PROPERTY LinksSound)
tlc_test(tlc_accounts_witness_add_resets         WAccAddResets         WAccAddResets.cfg         action
         PROPERTY RefusedChangesNothing)
tlc_test(tlc_accounts_witness_fallback_needs_sign_in WAccFallbackNeedsSignIn WAccFallbackNeedsSignIn.cfg action
         PROPERTY ServerPicksSignedIn)
tlc_test(tlc_accounts_witness_set_moves_other    WAccSetMovesOther     WAccSetMovesOther.cfg     action
         PROPERTY OnlyItsSession)
tlc_test(tlc_accounts_witness_default_unlinked   WAccDefaultUnlinked   WAccDefaultUnlinked.cfg   invariant
         PROPERTY DefaultLinked)
tlc_test(tlc_accounts_witness_set_ignored        WAccSetIgnored        WAccSetIgnored.cfg        action
         PROPERTY SetExact)
tlc_test(tlc_accounts_witness_reload_unchecked   WAccReloadUnchecked   WAccReloadUnchecked.cfg   invariant
         PROPERTY DefaultLinked)
tlc_test(tlc_accounts_witness_provider_keeps_harness WAccProviderKeepsHarness WAccProviderKeepsHarness.cfg invariant
         PROPERTY HarnessMatches)
tlc_test(tlc_accounts_witness_drop_instance_stays WAccDropInstanceStays WAccDropInstanceStays.cfg invariant
         PROPERTY InstanceHeld)
tlc_test(tlc_accounts_witness_add_instance_leaves_none WAccAddInstanceLeavesNone WAccAddInstanceLeavesNone.cfg
         invariant PROPERTY InstanceHeld)
tlc_test(tlc_accounts_witness_move_instance_silent WAccMoveInstanceSilent WAccMoveInstanceSilent.cfg action
         PROPERTY MovedInstanceIsTold)
tlc_test(tlc_accounts_witness_start_ignores_ai WAccStartIgnoresAI WAccStartIgnoresAI.cfg invariant
         PROPERTY NeverWeakerThanAI)
tlc_test(tlc_accounts_witness_start_ignores_billing WAccStartIgnoresBilling WAccStartIgnoresBilling.cfg invariant
         PROPERTY ApiAlwaysLimited)
tlc_test(tlc_accounts_witness_link_api_unlimited WAccLinkApiUnlimited WAccLinkApiUnlimited.cfg invariant
         PROPERTY LimitSound)
tlc_test(tlc_accounts_witness_add_ai_open    WAccAddAIOpen     WAccAddAIOpen.cfg     action
         PROPERTY NewAILimited)
tlc_test(tlc_accounts_witness_limit_silent       WAccLimitSilent       WAccLimitSilent.cfg       action
         PROPERTY LimitChangeIsTold)
tlc_test(tlc_accounts_witness_drop_moves_sessions WAccDropMovesSessions WAccDropMovesSessions.cfg action
         PROPERTY OutLeftAlone)

# Trace binding: the hub's random walks over accounts (accounts_walk), each a behaviour of Accounts.tla. Each walk of 400
# steps has the server move 5 to 11 sessions (settles and rotations) and takes TLC about two seconds.
foreach(seed 1 2 3 4)
    tlc_test(tlc_accounts_trace_seed_${seed} AccountsTrace AccountsTrace.cfg pass ACCWALK SEED ${seed} STEPS 400)
endforeach()

# The binding can fail: a hub that leaves a session on an account no longer linked to its AI, on its old harness
# when its account's provider changed, or on an instance its AI no longer has, or a server that starts a limited
# AI's driver open, must be rejected.
tlc_test(tlc_accounts_trace_faulty_stay_rejected AccountsTrace AccountsTrace.cfg invariant
         PROPERTY TraceMatches ACCWALK SEED 1 STEPS 400 FAULTY stay)
tlc_test(tlc_accounts_trace_faulty_harness_rejected AccountsTrace AccountsTrace.cfg invariant
         PROPERTY TraceMatches ACCWALK SEED 6 STEPS 400 FAULTY harness)
tlc_test(tlc_accounts_trace_faulty_instance_rejected AccountsTrace AccountsTrace.cfg invariant
         PROPERTY TraceMatches ACCWALK SEED 3 STEPS 400 FAULTY instance)
tlc_test(tlc_accounts_trace_faulty_limit_rejected AccountsTrace AccountsTrace.cfg invariant
         PROPERTY TraceMatches ACCWALK SEED 1 STEPS 400 FAULTY limit)

# The config repository (src/server/config_repo.h): real git in a directory of the test's own, with HOME there too and
# a bare repository beside it as the remote, by path; no network. POSIX, like nexus-server.
if(NEXUS_SERVER_PARTS)
    add_executable(config_repo_test config_repo_test.cpp)
    target_link_libraries(config_repo_test PRIVATE nexus_config_repo)
    target_compile_options(config_repo_test PRIVATE ${warnings})
    add_test(NAME accounts_functional_config_repo
             COMMAND config_repo_test ${CMAKE_CURRENT_BINARY_DIR}/config_repo_work)
    set_tests_properties(accounts_functional_config_repo PROPERTIES LABELS functional TIMEOUT 60)
endif()
