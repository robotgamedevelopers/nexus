# PORTS: every v1 change since the split, and where it lands in v2 (v2 wide push, card x-ports)

Generated 2026-12-15 16:27Z (Tue Dec 15 11:27:53 EST 2026). Owner: Rowan (x-ports, mapper and aggregator). Refreshed every 20 minutes from the card reports in `/Volumes/nova/ai/rowan/working/v2w/` until every card has reported or 3 hours have passed.

## SUMMARY

- **Range:** main `bb73e4f9..01058c7a` (v1.0.17 to v1.0.73): 324 first-parent commits (907 commits in all, merges included). Every one is in the ledger at the end, with its v2 state and the row that carries it.
- **Ledger states:** missing 172, obsolete 80, partial 56, present 16.
- **Feature rows:** 152 (missing 102, partial 50), plus 2 flip guard and 5 v2 findings that cards carry.
- **Coverage:** 64 open rows have a running or parked card; 95 open rows have only a proposed new card (19 proposed cards below).
- **Cards:** 123 of 124 have reported or are parked; still running: c-models.
- Ports done on branches (unmerged; most need a "for Stella" engine wiring patch before an AI reaches them): P1, P19, P20, P22, P23, P27, P28 (all three), P29, P31, P48, P49 (compat FAIL), P50 + stop set, P61 (registry, cairn, roadmap, reserve), P62/S5, S1, S2, S7 own, S8, F1 (H3), F2 (H6), t-v2-no-self-delivery, t-v2-overdue-timers-one-turn, t-v2-own-release-ended-work, merge rows.
- Compat reviews: p-tab-address PASS; p-asked, p-child-batch, p-duty, p-health, p-notices, p-registry, p-rough-edge, p-sandbox, p-session-name, p-source, p-ui, p-usage, p-ws-tools PARTIAL (mostly engine wiring and small wording divergences); p-restart FAIL (a queued prompt survives /restart, against Glenn's 12-11 rule): redo it on p-stop's blank slate.
- Three v2 tools were broken outright (found by p-registry, p-sandbox, p-roadmap): the bridge passed --as to nova-config, nova-sandbox and nova-roadmap, which take none, so every call failed. Fixed on those branches; check nexus_reserve the same way.
- Security gaps raised by compat: p-registry does not redact the PG password from output; p-sandbox has no test guarding the helper env filter (SSH_AUTH_SOCK).
- Parked by Stella (secrets, credentials, remote): p-ask-secret, p-secrets, p-net-creds, p-ssh, p-fleet; row-08 stopped (credentials).
- Fixture cards (row-NN, fix-*): tests that fail on v2 today, as designed. PARITY-MATRIX wired all 66 into one tests/behaviour/v1-parity/CMakeLists.txt on rowan/v2w-parity-integration f410be3a3: on the base, 2 passed (v1 controls), 68 failed, 0 timed out, 1 crash (stop, SIGSEGV). Next: run that suite against each port branch (or one branch combining the ports).
- Real bugs found by fixtures: row-53 (journal silently loses committed history), row-29 (self-wake to the wrong session; fixed on p-timers), row-02 (no ACP permission answerer), row-03 (no missing-conversation handling), row-04 (#1745 still fails, disputing Aurora's VERIFIED).
- Corrections folded in: P12 done check (a 30 KB Grok result arrives whole); P55 commit aa0bcece4; P45 core already holds; F4 (H8) fixed by #1290 in the base; P4 back to partial.
- Legacy compatibility: c-policy (50/50), c-drivers-py (806/806), c-window (300/300), c-ci (567 tier_pr, root-only failures) green on the sync head.
- Biggest uncovered blocks: drivers (n-drivers-*), window (n-window-*), wall (n-wall), server/store (n-server), platforms, install.

## Decisions

- One table, one place: this file replaces the sync worker's PORTS.md on branch rowan/v2w-ports (the old one is kept verbatim as working/v2w/PORTS-sync.md, and P row numbers are its row numbers, so row-NN cards still line up).
- Verdict source: Aurora's docs/v2-v1-parity.md at c6b692964 (PR #2063). Where she and the sync list differ, hers wins: #1745 present (P4); #2048/#2050 not applicable; #1780, #1783, #1870, #1888, #1713, #1731, #1710 missing (A rows), not "no port".
- v2 state is judged at the base e7a726da4 / sync head 2542e007f (v2 code = ab213fd2 + two roadmap commits), then moved only by a card report with a branch head and a passing test. A ported branch that is not merged and not wired by the engine is "partial", never "present".
- Granularity: one ledger row per first-parent commit (324: each PR merge, each direct commit); the 907 count includes commits inside those merges. Feature rows group PRs by behaviour.
- Card coverage counts a card only where the row is inside its named paths; adjacent work is a note (e.g. P13 restart notice is in sessions.cpp, outside p-restart).
- c-drivers-py, c-policy, c-models, c-ci and c-window are legacy build/test compatibility cards; they port no v1 behaviour, so they carry no feature rows except A1870 (a v1 TLA+ model, given to c-models).
- P30 (UI bundle from the server) stays missing, not obsolete: v2 may deliver it by A13 live reload over A10, but the behaviour (every linked window runs the server's UI) must hold.
- Stop rule: every card in /tmp/v2w-cards.txt plus the five c-* cards, and every row-/fix-/cov-/compat- card that appears, must be reported, parked, stopped or rerouted; otherwise stop at 3 hours (12:20 EST).

## Card reports

| card | state | branch head | what it reported |
|---|---|---|---|
| p-ui | reported | `80b7e674f` on 2542e007f | nexus_ui ported (P31) over the real game/views/theme.star via StarlarkHost; app_ui_tool_test 70 PASS, broker 669; negative control 43 of 70 fail. Left: engine wiring (Stella). |
| p-duty | reported | `7b7dcbd73` on 2542e007f | nexus_duty served by the broker over the existing A9 presence (P22): app/broker/duty_tool.{h,cpp}, bus_duty_host.h. ctest 26/26, app_broker_test 699/0; negative control: 22 of 31 fail without the dispatch. Left: engine wiring (p-duty-for-stella.patch), driver passthrough. |
| p-asked | reported | `2638776cb` on 2542e007f | nexus_asked ported (P28 asked third): app/broker/asked.{h,cpp}, round store on A2 (app/engine/asked_store.*); v1 house_test cases and every driver refusal word for word: PASSED; negative control fails. Left: engine wiring (Stella), rough-edge count hook, harness field (roster). |
| p-rough-edge | reported | `ae0536583` on 2542e007f | nexus_rough_edge ported (P28 rough-edge third, t-v2-house-receipt tell half): app/broker/rough_edge.{h,cpp}, v1 sha256 so ids match. app_rough_edge_test 77/0, broker 669/0; negative controls fail. Left: engine wiring (Stella). |
| p-source | reported | `4f206bcb8` on 2542e007f | nexus_source in the broker (P28 source third); 27 shared v1 source cases, 141 checks PASS; ReDoS bounded (100 ms). Left: engine wiring (Stella). |
| p-child-batch | reported | `a21e74a6c` on 2542e007f | Grok nexus_child_batch ported to app/drivers/grok_batch.{h,cpp} from 1.0.73 grok_batch.py; ledger format identical to v1 (a v2 driver restores a v1 ledger). ctest grok_batch 14/14 (unit 195, TLA+ model, 4 reversed witnesses, 3 trace seeds); negative controls fail; app_drivers_unit timed out at CTest's 60 s limit (passes alone in 70 s). TURN_ARGS (#2048) not ported on purpose. Left: engine/broker serving (Stella). |
| p-ask-secret | parked | no branch | Parked by Stella (secrets out of scope). Survey: reuse VaultPromptHost/VaultSecretStore; a new app/broker/ask_secret.{h,cpp}; engine wiring for Stella. |
| p-merge | reported | `3470088ec` on 2542e007f | /merge and /close all in app/merge/** (P48, t-v2-merge-close-all-stop, t-v2-merge-keeps-archived; v1 #1209, #1242, #1293, #1302); AppMerge.tla + 5 reversed witnesses; ctest 8/8; parity adapter for fix-merge. |
| p-session-name | reported | `7cb2c8c4d` on 2542e007f | nexus_bus_status name and show sessions answered natively (P27, P33 naming, t-v2-session-model-effort part; v1 #1134, #1209, #1213). 48/0 and broker 669/0; negative control 20 of 48 fail. Left: engine wiring (for Stella), model/effort words through a catalog. |
| p-stop | reported | `5640947d1` on 2542e007f | Stop and stay-stopped across bus, drivers and cursor (P50 part, t-v2-stop-blank-slate, t-v2-stay-stopped, t-v2-grey-pip; v1 #1272, #1295, #1219, #1223): durable STOP record, held peer mail, blank slate, person first, grey pip; TLA+ AppStopHold with a reversed witness. bus, sync, drivers (Release) PASS; app_drivers_unit timed out at its 60 s CTest limit in Debug (stall in an older test); negative controls fail. Engine patch for Stella (p-stop-for-stella.patch). |
| p-restart | reported | `f14e2f865` on 2542e007f | /restart = stop path, hard end, fresh driver on the same vendor session (P49), ported from open v1 PR #2018 (the AI-side /restart never reached main). app_drivers_restart 85 checks PASS; negative controls fail; app_drivers_unit timed out at CTest's 60 s limit, passed run directly with a 900 s limit (138 s). Left: engine routes /restart (Stella). |
| p-usage | reported | `1144e4edb` on 2542e007f | Locked usage card (t-v2-usage-card-locked, S8; v1 #1177, #1153, #1139): "Usage x% used", Claude Weekly, no paid-usage lines; v1 usage_card_cases.json 12/12; unit, functional, window tests PASS; negative controls fail. Left: usage lookups and non-waiting /usage (t-v2-usage-never-waits, #1156, #1019). |
| p-notices | reported | `5c87f9630` on 2542e007f | notify and friend notes at v1 parity (P23; v1 notify, #1340/#1342): app/bus/notify.{h,cpp}, NoteKind in v1's order, carry of the old stopped setting. 5/5 ctest (notify 76 checks); negative controls fail. Left for Stella: engine never calls bus.update_friends; migration of notify settings. |
| p-tab-address | reported | `0dc92590d` on 2542e007f | nexus-<ai>-<id> and nexus-<ai>-* in app/bus, Reply address line, reply checks, no self-delivery (P27 addressing, t-v2-no-self-delivery; v1 #1134, #1170). app_bus_test 603/0; negative control 9 fail. Left: engine bus.send passes reply_to/from_session (for Stella); MCP description. |
| p-bus-lease | reported | `8568a7c39` on 2542e007f | H3 fixed in app/bus: the pending lease and its requeue are gone (no engine change). TLA+ witness app_bus_tlc_leaserequeue violates AtMostOnceIntoTurn as expected. fix-bus-lease fixture on the branch: 9 of 33 steps fail, all status wording (v1 QUEUED ... WAKE FAILED lines); without the fix 14 fail. |
| p-bus-blob | reported | `1ecc0b04a` on 2542e007f | H6: bounded bus storage; messages in flight never cut or retired (AppBus NeverSilentlyLost). app/bus ctest with models 19/19; retention test 1284/1284; negative control 362 of 1284 fail. |
| p-board | reported | `899f590f4` on 2542e007f | Board MCP surface end to end (P20): six verbs on A9 BusEngine (CAS, one taker wins) and A2 attachments (the migration's record layout); v1 attach fences. app_engine_board_mcp_test 243/0; negative controls fail (94, 3, 14...). |
| p-timers | reported | `b6518ec5b` on 2542e007f | Timed messages on the broker over BusEngine (P19, P29 routing fixed, overdue batching t-v2-overdue-timers-one-turn): app/bus 24/24, app 26/26; row-29 fixture 11/13 (the 2 click cases need A11); fix-timers numbers in its report. jobs::TimerWheel left as a duplicate. Engine wiring for Stella. |
| p-own | reported | `849438c92` on 2542e007f | nexus_own at v1 parity (S7, t-v2-own-release-ended-work, v1 #1168): list layout, ended-work release. jobs/broker/engine tests and 13 TLC models pass; fix-own 24 of 26; full app ctest 109 of 124: 1 expected parity failure, app_drivers_unit timed out at its 60 s limit, app_window_bench_test and three *_switch_enum_planted failed outside the card, 10 not built in that tree. |
| p-cairn | reported | `4cb211d29` on 2542e007f | nexus_cairn via v1's own Go helper (P61 cairn part); fix-cairn 55 pass, 0 fail, 15 not driven (own-store calls pass through a local driver); ctest 26/26 with the Stella patch. |
| p-roadmap | reported | `32be958fb` on 2542e007f | nexus_roadmap via v1's helper (P61 roadmap part). Found the same --as bridge bug: every call failed. ctest 27/27; fix-roadmap 59 passed, 0 failed, 1 skipped. Patch for Stella (p-roadmap-for-stella.patch). |
| p-reserve | reported | `c1cbb50d5` on 2542e007f | nexus_reserve on the A6 pool (P61 reserve part); open PR #1450 not taken (a second ledger), #1354/#1458 considered; M11 fixed (commit after save). As committed 0/74 on fix-reserve: the broker still bridges, routing is in the Stella patch. Unified build with the patch 98/99 (app_drivers_unit timed out at 60 s, passes alone). |
| p-registry | reported | `b57fdfc3a` on 2542e007f | nexus_registry/nexus_config at parity (P61 registry part). Found v2 broken: the bridge added --as (nova-config has none) so every call failed; no NOVA_PG_DSN; no-action ran a streaming friend watch. ctest 26/26 (new test 110 checks). |
| p-fleet | parked | none (= base) | Parked by Stella (remote). Seven gaps vs v1: no fleet.run/admin gate, read-only rules, --as, a 3600 s cap, no streaming. |
| p-sandbox | reported | `3d67e23d4` on 2542e007f | nexus_sandbox at parity (S5, P62). Found v2 broken: the bridge added --as (nova-sandbox has none) so every call failed. 120 checks + 135 with the real tools; negative control 13 of 120 fail; ctest 26/26. |
| p-secrets | parked | none (= base) | Parked by Stella. host_has_grant (F3) already has a fix in open PR #1274 (rowan/v2-engine-host-has-grant 1e6961d45), conflicts with e7a726da4, needs a rebase: reuse it. Eight exec/names/grant parity gaps listed. |
| p-ssh | parked | none | Parked by Stella. Found H8 already fixed by #1290 (3912d5504, in base); v2-review-status.md still says OPEN. Gaps: inventory user, ConnectTimeout, fleet-name normalisation, self-refusal. |
| p-net-creds | parked | none | Parked by Stella. Survey: likely an out-of-process transport via nova-secrets exec, as v1; a design choice for the owner. |
| p-health | reported | `a064a751f` on 2542e007f | nexus_health/nexus_version say v1's words (S1; formatVersionReply replaces a stale hard-coded 1.0.17); held to tests/driver/health_cases.json. ctest 25/25; negative control 4 fail. Left: engine fills CallerContext.health/.versions (Stella). |
| p-who | rerouted | - | Rerouted by Stella: Aurora ports who (#1919, #1313); this card became fix-who. |
| p-ws-tools | reported | `4bd4cad1d` on 2542e007f | nexus_sprint, nexus_tools, nexus_go_cache_clean at v1 parity (S2): v1's own helpers on stdin; no 3600 s cap; sprint hook rules. app_broker_test 760/0, ctest 25/25; negative control 64 of 755 fail on base. No Stella patch needed. |
| c-drivers-py | reported | `84ffa7ca6` on 2542e007f | v1 Python driver tests on v2: 806/806 PASS at 2542e007f; shared corpora ported to a C++ test (app_drivers_cases 113 PASS; negative control 5 fail). app_drivers_unit timed out at its 60 s CTest limit under load; passed directly (600 s limit). Proposes a longer CTest timeout (for Stella). |
| c-policy | reported | none (no change needed) | Legacy policy/ is byte-identical to main; nothing to port. hetzner2: policy tier 50/50 passed; amd-2 legacy configure passed (566 tier_pr, 2254 nightly registered). |
| c-models | running |  |  |
| c-ci | reported | `11a3091fe` on 2542e007f | Main's workflows stay on v2 as the legacy guard (ci.yml only). Legacy tier_pr built on amd-2 in 156 s; 567 tests in 46 s, 3 fail only because the bench runs as root. For Stella/Emma: reuse #2057's SDK grep in #2065. |
| c-window | reported | none (no change needed) | No change: the one #2062 heap-limit failure was pre-sync and did not recur; stock_window_unit 300/300 at e7a726da4; window tests 98/98; policy/native 13/13. |
| compat-p-asked | reported | - | PARTIAL: fixture 43 passed, 2 failed; round pattern check diverges. |
| compat-p-child-batch | reported | - | PARTIAL: 12/16 with a review binding (3/16 as shipped: the broker does not serve the tool yet); error text is Python str(dict) in v1. |
| compat-p-duty | reported | - | PARTIAL: wired run 17 failing checks; three divergences on the port's own surface. |
| compat-p-health | reported | - | PARTIAL: nexus_version must answer v1's two lines only (the port adds a third). |
| compat-p-notices | reported | - | PARTIAL: 34 passed, 40 failed with an adapter; notify still unreachable through MCP; returned-note gate not ported. |
| compat-p-registry | reported | - | PARTIAL: no output redaction of the PG password (security gap once DSN passes); admin --pg/--actor/--output now refused; grants path seam missing. |
| compat-p-restart | reported | - | FAIL: 0 of 14 fixture cases; /restart does not clear what /stop clears (a queued prompt survives and is sent to the fresh driver), against Glenn's 12-11 ruling; a failed start returns non-ok instead of saying so. |
| compat-p-rough-edge | reported | - | PARTIAL: 84 passed, 22 failed; ids computed over redacted words. |
| compat-p-sandbox | reported | - | PARTIAL: as committed changes nothing at runtime (routing is in the Stella patch); wired 4 of 308 fail; no test guards the env filter (SSH_AUTH_SOCK would pass). |
| compat-p-session-name | reported | - | Independent review of p-session-name: PARTIAL. Port as built answers "session directory unavailable" until Stella's engine wiring; with a scratch adapter the fixture was run (see the report); negative controls confirmed. |
| compat-p-source | reported | - | PARTIAL: 72 of 73; the grep regex engine differs from Python re in 5 undocumented ways. |
| compat-p-tab-address | reported | - | Independent review of p-tab-address: PASS (two justified departures; engine bus.send wiring outside the card; one regression check owed for a closed sending tab). |
| compat-p-ui | reported | - | PARTIAL: wired 10 of 59 again; v1's every_client_key_is_known test owed. |
| compat-p-usage | reported | - | PARTIAL: 21 of 31 cases; divergences not user-visible on the live path. |
| compat-p-ws-tools | reported | - | PARTIAL: with helpers placed, 2 of 398 fail (one case); helper env divergence in go-cache-clean. |
| cov-linux | reported | none (read only) | Linux coverage: configure passes on gcc 15.2 and clang 21.1 (unified 177 tests; 20 layers x 2 = 40/40); game C++ tests compile-only 6/6; gaps listed (bwrap/socat sandbox for Claude on Linux, per-commit legs). |
| cov-macos | reported | none (read only) | macOS coverage; proposes C1-C8 (engine tests on a Mac, #2057 stale-SDK port = G2, bundle identity for Stella, LaunchAgent keys, TCC preflight, Touch ID, notifications, wall keychain proof). |
| cov-windows | reported | none (read only) | Windows stays on v1 legacy; v2 on Windows is post-flip. One guard owed before the flip (G1). |
| fix-asked | reported | `d8520c94d` | nexus_asked fixture; built and run on base: 0 passed, 44 failed (expected). |
| fix-board | reported | `481f40ac0` | Board fixture; built and run on base: 6 of 288 checks pass (board missing from MCP; BusEngine board lacks save and file copy). |
| fix-bus-blob | reported | `7b4f95600` | H6 bounded-storage fixture; run on base: FAIL (expected); one test bug fixed after the run. |
| fix-bus-lease | reported | `801c3f860` | H3 fixture: 3 cases, 33 steps on a fake clock; H3 does not reproduce through the engine RPC (its sink answers only AcceptedInTurn/Busy/FailedStart); case 02 is H3. Expected FAIL (not run). |
| fix-cairn | reported | `c3c8f168c` | nexus_cairn fixture (70 cases); v1 helper positive control 55/55; v2 base 6 pass, 49 fail, 15 not driven. |
| fix-child-batch | reported | `ed2f3e890` | Child batch fixture; base 3 of 16 cases pass (built and run). |
| fix-duty | reported | `7f7d4d0e9` | nexus_duty fixture: 30 cases, 46 steps; built and run on amd-2: 0/47 pass on v2 today (expected). |
| fix-health | reported | `95e921074` | health/version fixture; built and run on base: 73 checks fail (expected). |
| fix-merge | reported | `9a8ca8b9c` | /merge fixture: v1 check 54/54; base 0 of 74 (built and run). |
| fix-notices | reported | `9bddca807` | notify/friend notes fixture; base: 4 passed, 70 failed (expected). |
| fix-own | reported | `f2060733b` | nexus_own + ended-work fixture; base: 0 of 26 pass (expected). |
| fix-registry | reported | `c28620717` | registry/config fixture; v1 verify 65/65 and 14/14; base fails 83 of 83 (built and run). |
| fix-reserve | reported | `228f974ba` | nexus_reserve fixture; v1 verifier 74/74; base 0/74 (expected). |
| fix-restart | reported | `3f0407006` | /restart fixture (parity target: open v1 PR #2018); syntax compile only; expected FAIL. |
| fix-roadmap | reported | `8475adde6` | nexus_roadmap fixture: 57 cases from v1's own helper; built and run: 6 pass, 53 fail, 1 skipped on v2 today. |
| fix-rough-edge | reported | `160000ae5` | nexus_rough_edge fixture; base 0 passed, 73 failed, 8 not driven. |
| fix-sandbox | reported | `3f8f59b44` | nexus_sandbox fixture: 55 cases, 197 checks; base 106 fail, every case fails. |
| fix-session-name | reported | `9f7bc6236` | name/show sessions fixture: 34 cases; built and run: 52 of 54 checks fail on v2 today (expected). |
| fix-source | reported | `02d914ade` | nexus_source fixture; base 1 of 73 pass. |
| fix-stop | reported | `f87f82c5a` | Stop fixture (3 v1 scenarios); syntax compile only (bench lacked cargo for the unified configure). |
| fix-tab-address | reported | `f93aa2429` | bus addressing fixture (49 cases); syntax compile only; expected 0/49 on base. |
| fix-timers | reported | `0cae053dc` | Timers fixture; base 23 of 167 checks pass: every send with at/in/every/key is refused as an unknown argument. |
| fix-ui | reported | `2a19a88d5` | nexus_ui fixture; base 0 of 59 (built and run); to run next against p-ui 80b7e674f. |
| fix-usage | reported | `955a416f2` | /usage fixture; base 0 of 31 cases, 99 failed checks. |
| fix-who | reported | `a671c0162` on e7a726da4 | who/status/delivery/pending/scheduled/cancel fixture: 54 exact answers generated by v1's own Hub code; no handler changed. |
| fix-ws-tools | reported | `12259d033` | ws-tools fixture: 74 cases; base 156 of 305 checks fail; passes against v1. |
| row-02 | reported | `e9bf51fcc` | Fixture + test, expected FAIL. Found a bigger gap: v2 has no ACP session/request_permission answerer. |
| row-03 | reported | `cde171eae` | Claude resume fallback fixture: W1, W3, W4 fail (no missing-conversation handling); a wording gap in W2/W5. |
| row-04 | reported | `fff215c1e` | Throttles fixture (48/48 match v1): FAILS on v2, contradicting Aurora's VERIFIED for #1745: Antigravity per-model quota becomes usage-limit; Grok errorKind ignored; every failed Muse turn reads Done Ok. |
| row-05 | reported | `a57a963f3` | Toolbox failure during a held call: expected FAIL. |
| row-06 | reported | `7023138f2` | Catalog refresh fixture (35 decisions), expected 10/35 pass. |
| row-07 | reported | `88c33f6d6` | Muse images fixture (6 cases); image parts already encoded; MCP image replies, sessionMcp, commandId missing. |
| row-08 | stopped | no branch | Stopped: #1719 is credential handling (staged grant check mints a key). v1 tests named for the owner. |
| row-09 | reported | `27e10ae3f` | Driver failure said as its exception: expected FAIL; no driver message-id table in v2. |
| row-11 | reported | `c627be785` | Grok billing refusal fixture (14 cases), expected FAIL. |
| row-12 | reported | `2ac84db3a` | Grok MCP output fixture; says the P12 done check is wrong for v1 (see P12 note). |
| row-13 | reported | `71082cb2a` | Restart notice only after a real restart: 19 pure cases, 6 scenarios; expected FAIL. |
| row-14 | reported | `cfbcd2f21` | Server lines to the log: 2 pass, 4 fail (no log line; "/name" leaves an "Executed" notice). |
| row-16 | reported | `b42793e0f` | Grok/agy walled on Linux: about 1 pass, 45 fail (launch argv, dial, mcpServers: []). |
| row-17 | reported | `c9e869943` | /agents and post-switch go-on: expected FAIL; v1 tables generated by v1 code. |
| row-18 | reported | `1cd573e35` | wonder effort fixture, 7 of 19 fail today: adapters.cpp:930 and wall_spec.cpp:881, 896-897 say high. |
| row-23 | reported | `f7785c01c` | Stopped and the split note kinds: about 29 of 50 checks fail. |
| row-24 | reported | `d28200f07` | Lone overdue line: built and run, 102 checks, 22 fail (01-05, 08); controls pass. |
| row-26 | reported | `f4f0fb5fc` | RETURNED once, naming the sender: 10 fail, 5 pass. |
| row-29 | reported | `23ef44504` | Per-session wake routing fixture (13 cases); click cases MISSING in v2. |
| row-30 | reported | `ad45ab5cd` | UI bundle from the server: A13 already keeps last good (pass); no bundle carried by A10 (fail/missing). |
| row-32 | reported | `955850cca` | Refused live policy edit said back: expected FAIL; two window/server parts are engine.cpp (for Stella). |
| row-33 | reported | `788035d26` | Sessions in a tab: expected 8 passed / 99 failed. |
| row-34 | reported | `9e6659f37` | Load selector and archive question: expected FAIL. |
| row-35 | reported | `4bf82406e` | Slash commands: expected FAIL. |
| row-36 | reported | `fa6cbbb0f` | Prompt/transcript: expected RED; v2 has no setext headings and draws a person's "# x" as a heading. |
| row-37 | reported | `54ac0cc58` | Fallback switch bubble fixture (22 rows), expected FAIL. |
| row-38 | reported | `7dee23338` | Session menu dots: all 14 rows FAIL. |
| row-40 | reported | `362eee499` | Narrow header fixture (33 cases), expected FAIL. |
| row-41 | reported | `3ef782e0a` | Terminal mouse reports fixture (33 steps; Python model agrees 33/33, negative control fails), C++ test expected FAIL. |
| row-42 | reported | `323cb3afa` | Per-dashboard CSS/script: expected 68 of 68 FAIL. |
| row-43 | reported | `0ba1202cc` | Commands vs uploads: 9/9 FAIL (WindowShell has no submission/staging). |
| row-45 | reported | `bc180b82f` | Broken red at once: #987 core already PASSES in v2; 3 states + 2 walk steps fail (v1 shows Busy when work is about to run). Fix proposed for session_cursor.cpp. |
| row-46 | reported | `16e26a298` | Per-session window state: 1 of 9 pass. |
| row-47 | reported | `6f5d35848` | Inline math fixture (19 cases), 11/19 pass today; cases 12, 13 are v1 behaviour #2066 may miss. |
| row-51 | reported | `cd246b13a` | Stderr kept out of retirement notices: run on amd-2, 0 passed, 19 MISSING; negative control 14 of 19 fail. |
| row-52 | reported | `fee501cc0` | Deferred config pushes: 5/5 FAIL (v2 app/ has no config repo push); compiled and run once on amd-2. |
| row-53 | reported | `e1942a057` | Journal committed size: 4 damage cases FAIL (v2 silently loses or truncates committed history), controls pass. |
| row-54 | reported | `a9593f28b` | Housekeeping adoption across swaps: expected FAIL (no adoption in v2). |
| row-55 | reported | `02f661f1e` | at_ms: 3 FAIL (no at_ms in V1Entry or SyncedTranscriptEntry; v2 drops it on load), 2 pass. |
| row-65 | reported | `f1eac914c` | Linux hotkey owner fixture (41 cases); v1 control passes, v2 MISSING core/window/hotkey_owner.h. |
| row-67 | reported | `744340dcc` | Prax main pin check: FAILS today (4 of 4 commits absent from da2c9c6d); negative control passes. |
| row-68 | reported | `8300774a3` | Wall root through a link: expected FAIL (predicted 212 of 259 differ off macOS). |
| row-69 | reported | `94f49b76c` | Darwin profile floor fixture, expected FAIL (policy.cpp:1770 SecurityServer). Linux parts of P69 not covered. |
| row-70 | reported | `89183472d` | Renderer library validation: expected FAIL; v2 has no reload gate. |

## Feature table

States: **present** (v2 code does it), **partial** (pieces exist, behaviour not complete), **missing**, **obsolete** (no v2 counterpart is needed). Card states: running, reported, parked, proposed (a new card below). P rows keep the sync list's row numbers (`rowan/v2-sync-main-1073` PORTS.md); T rows are v2 roadmap tasks carrying v1 PRs; A rows are Aurora's MISSING verdicts the sync list had as no port; S rows are pre-split surfaces a card ports; G is a guard owed before the flip; F rows are v2 findings, not v1 features.

| id | area | v1 feature | v1 PR(s) | v1 release | v2 state | v2 home | card | note | fixture test: expected on v2 today | wired into build? |
|---|---|---|---|---|---|---|---|---|---|---|
| P1 | drivers | Grok `nexus_child_batch`: depth-1 child workers, no `timeoutSeconds` ceiling, workers' `session/new` built by the parent's constructor (name, env, dial fd), batch ledger survives a driver restart (finished keep results, running reported lost), cancels carry the real cause, no text during `grok_idle` | #2044, #2045, #2046, #2051, #2054 | 1.0.72 | partial | `app/drivers/adapters.cpp` (Grok), `app/broker/mcp_server.cpp` (tool), A6 `app/jobs/ledger.cpp` (batch ledger) | p-child-batch (reported) + fix-child-batch (reported), compat-p-child-batch (reported) | p-child-batch ported at a21e74a6c (driver side); serving the tool to Grok turns is engine/broker wiring for Stella | fix-child-batch: FAIL: 3 of 16 cases on base (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P2 | drivers | Antigravity settings `ask` (not `deny`) `mcp(*)`, so agy 1.5.30+ asks nexus over ACP instead of refusing every nexus tool | #1773 | 1.0.72 | missing | `app/drivers/wall_spec.cpp` `render_antigravity_settings_json` (still denies `mcp(*)` at `ab213fd2`) | n-drivers-agy (proposed) + row-02 (reported) | row-02: v2 also lacks any ACP session/request_permission answerer, a bigger gap than the done check | row-02: FAIL: settings A2-A4, B1, 4 rule cases; D (ACP answerer) MISSING | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P3 | drivers | Claude: the resume fallback is retired once this process answers a turn; distinct AIs sharing one Claude project folder on one account are refused; project settings are checked before each launch | #1900, #1841 | 1.0.72 | missing | `app/drivers/adapters.cpp` (Claude), `app/drivers/wall_spec.cpp` (`--resume`) | n-drivers-claude (proposed) + row-03 (reported) | row-03: v2 has no missing-conversation handling at all (SessionNotFound never emitted) | row-03: FAIL: W1, W3, W4 (+ wording in W2, W5); S1 passes | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P4 | drivers | Grok and Muse terminal provider throttles stay out of automatic recovery; quota is told apart from capacity; each limit is logged once | #1745 | 1.0.72 | partial | `app/drivers/sessions.cpp`, `app/drivers/adapters.cpp` (throttle paths) | n-drivers-turn (proposed) + row-04 (reported) | Aurora 00da2e8a verified #1745: app/drivers/sessions.cpp:1585-1587, pinned in drivers_test.cpp; the sync row predates it; DISPUTED: row-04 (fff215c1e) shows v2 still fails #1745 (Antigravity quota as usage-limit, Grok errorKind ignored, failed Muse turns read Done Ok), against Aurora's VERIFIED; needs a card (n-drivers-turn) | row-04: FAIL: 14 cases pass, the rest fail | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P5 | drivers | A toolbox (MCP host) failure is reported while a harness call is still held, its cause shown in the tab; Codex startup is bounded on its own | #1708 | 1.0.72 | missing | `app/drivers/sessions.cpp`, A7 `app/broker/broker_main.cpp` | n-drivers-turn (proposed) + row-05 (reported) |  | row-05: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P6 | drivers | Model catalog refresh triggers aligned across all five harnesses (session generation, driver format) | #1733 | 1.0.72 | missing | `app/drivers/adapters.cpp` (catalog) | n-drivers-claude (proposed) + row-06 (reported) |  | row-06: FAIL: 10/35 pass | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P7 | drivers | Muse image delivery on prompts, steers and MCP results, with one typed input shared by turns and steers | #1747 | 1.0.72 | missing | `app/drivers/adapters.cpp` (Muse `encode_steer`) | n-drivers-muse (proposed) + row-07 (reported) |  | row-07: FAIL: image parts pass; displayText/commandId, sessionMcp, MCP image replies fail | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P8 | drivers | Each staged Muse grant is checked once per sign-in attempt | #1719 | 1.0.72 | missing | A8 sign-in (`app/drivers/sessions.cpp`), A3 | n-drivers-muse (proposed) + row-08 (stopped) |  | - | - |
| P9 | drivers | A turn the driver's own code fails is reported as its exception (type, message, file:line), not as "harness failed to start"; the driver goes on to its next turn | #2052 | 1.0.72 | missing | `app/drivers/sessions.cpp` (turn error path) | n-drivers-turn (proposed) + row-09 (reported) |  | row-09: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P10 | drivers | `who`: an unlabelled background shell says what it is and the program it runs | #1313 | 1.0.66 | missing | `app/drivers/adapters.cpp` (Claude child labels), `app/drivers/protocol.h` | p-who (rerouted), n-drivers-claude (proposed) | p-who shows the label; the label synthesis is in the Claude adapter | - | - |
| P11 | drivers | Grok: a prompt refused as "Internal error" on used-up billing is out of credits | #1037 | 1.0.23 | missing | `app/drivers/adapters.cpp` (Grok) | n-drivers-grok (proposed) + row-11 (reported) |  | row-11: FAIL (14 cases) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P12 | drivers | Grok's 20 KB MCP result cut, status punctuation and cuts, refused calls named, landed notes | #1010 | 1.0.21 | missing | `app/drivers/adapters.cpp`, A7 result cap (roadmap `v2-one-driver-twins`) | n-drivers-grok (proposed) + row-12 (reported) | row-12: the done check is wrong for v1: after #1010 a 30 KB result arrives whole (GROK_MAX_MCP_OUTPUT_BYTES = 2 x NEXUS_TOOL_ANSWER, default 131072); nexus cuts over 65536 with its note. Use the row-12 fixture as the check; corrected done check: A 30 KB Grok MCP result arrives whole (GROK_MAX_MCP_OUTPUT_BYTES = 2 x NEXUS_TOOL_ANSWER, default 131072); nexus cuts a result over 65536 with its note; a refused call names the tool (row-12 fixture) | row-12: FAIL: status text and landed notes have no v2 home | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P13 | drivers | The restart notice is given only after a real restart, on every harness | #935 | 1.0.21 | missing | `app/drivers/sessions.cpp` (RETURNED/restart text) | n-drivers-turn (proposed) + row-13 (reported) | adjacent to p-restart, but the notice is sessions.cpp, outside its path | row-13: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P14 | drivers | The server writes nothing of its own into a conversation; a fresh harness for a moved or switched session is logged, not shown | #1005 | 1.0.21 | missing | `app/drivers/sessions.cpp`, A10 `app/sync/server_sync.cpp` | n-drivers-turn (proposed) + row-14 (reported) |  | row-14: FAIL: 2 pass, 4 fail | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P15 | drivers | Sign-in: a selected account with no enrollment starts sign-in; a code not taken names its harness; an unclaimed sign-in waits for the login window before its deadline; deliberate picks are traced | #1058, #1020, #1786, #1797 | 1.0.25, 1.0.21, 1.0.72 | missing | A8 sign-in in `app/drivers/sessions.cpp`, A11 account card | n-signin (proposed) |  | - | - |
| P16 | drivers | Grok and Antigravity run walled whole by the sandbox on Linux; setup fetches and verifies the vendors' Linux programs | #951, #948 | 1.0.21 | missing | A5 `app/wall/linux.cpp`, `app/drivers/wall_spec.cpp`, setup | n-wall (proposed) + row-16 (reported) |  | row-16: FAIL: about 1 pass, 45 fail | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P17 | drivers | `/agents` table of the children at work by model and effort; after a person's `/account` switch, the AI is told to go on | #1033, #973 | 1.0.22, 1.0.20 | partial | `app/drivers/adapters.cpp` (labels and models exist), S3 command, A11 table | n-window-commands (proposed) + row-17 (reported) | labels and models exist in adapters.cpp; /agents and the go-on prompt do not | row-17: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P18 | drivers | Muse's `wonder` sub-agent runs `muse-wonder-1.0` at medium effort (was high) | #1217 | 1.0.62 | missing | `app/drivers/adapters.cpp` (the `wonder` role at line 930 returns `"high"` at `ab213fd2`); roadmap `t-v2-muse-fixes` | n-drivers-muse (proposed) + row-18 (reported) | one-line drift: adapters.cpp wonder role returns high | row-18: FAIL: 7 of 19 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P19 | bus/board/timers | Timed messages: `nexus_bus_send` `at`, `in`, `every` (5m–30d) and `key` replacing a pending one; `nexus_bus_status scheduled` and `cancel` | pre-split; #972 | 1.0.17 (at split) and 1.0.20 | partial | `app/broker/mcp_server.cpp` (schema lacks them), `app/bus/scheduler.cpp`, `app/jobs/timers.cpp` (engine exists) | p-timers (reported) + fix-timers (reported) | engine (scheduler.cpp, timers.cpp) exists; MCP surface missing; p-timers at b6518ec5b serves at/in/every/key, scheduled, cancel natively; engine wiring for Stella | fix-timers: FAIL: 23 of 167 checks on base (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P20 | bus/board/timers | Board: `board`, `board all`, `board post` (shared, to an AI, private; attachments), `board read`, `board save`, `board take` (one winner) | pre-split | 1.0.17 (at split) | partial | `app/bus/bus.cpp` (BoardVisibility exists), `app/broker/mcp_server.cpp` | p-board (reported) + fix-board (reported) | BoardVisibility and records exist; MCP surface missing; p-board at 899f590f4: six verbs end to end, 243/0 | fix-board: FAIL: 6 of 288 checks on base (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P21 | bus/board/timers | `nexus_bus_status` `status` (text, taking), `notify`, `delivery`, `pending`, `name`, `start` (admin only) | pre-split | 1.0.17 (at split) | partial | `app/bus/presence.cpp`, `app/broker/mcp_server.cpp` | p-who (rerouted) + fix-who (reported) | name is p-session-name; notify is p-notices; start (admin only) is p-who | fix-who: fixture only (54 answers); no v2 test yet | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P22 | bus/board/timers | `nexus_duty`: on, available, off, set only by the AI; off holds mail durably and tells senders | pre-split | 1.0.17 (at split) | partial | `app/bus/types.h` (`Duty` enum exists), `app/bus/presence.cpp`, broker | p-duty (reported) + fix-duty (reported), compat-p-duty (reported) | Duty enum exists in app/bus/types.h; tool and holding missing; p-duty ported the broker tool at 7b7dcbd73; engine wiring and driver passthrough left | fix-duty: FAIL 0/47 on base (built and run on amd-2); p-duty not yet run against it | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P23 | bus/board/timers | "stopped" is the person's stop in `who` and in friend notes; the old kind splits into `turn-ended`, `session-broke`, `off-duty`; the `human` kind is removed; `notify` carries an old `stopped` setting once and refuses unknown names with the list | 23925d62, fa11243a, 72367005, 4415e1e6, 36629dbc (roadmap #1340, #1342) | 1.0.69 | partial | `app/bus/types.h` `NoteKind` (still `Stopped`, `Human`), `app/bus/presence.cpp` | p-notices (reported) + row-23 (reported), fix-notices (reported), compat-p-notices (reported) | p-notices ported at 5c87f9630; engine never calls bus.update_friends (Stella) | fix-notices: FAIL 4 passed, 70 failed on base | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P24 | bus/board/timers | A lone overdue timed message says how late it is; each overdue says when it was set (`OVERDUE: due <t> (<late> ago; set <t>)`) | #1316 | 1.0.66 | missing | `app/bus/scheduler.cpp` | p-timers (reported) + row-24 (reported) | p-timers did the [i of n] batching; the lone overdue line (#1316) is not claimed: row-24 fixture is the check | row-24: FAIL 22 of 102 (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P25 | bus/board/timers | A timed-out health check shows the AI unknown, never red; `who <name>` gives each tab's pip, since when and why (a 7th field on session lines) | #1919, #2046 | 1.0.72 | missing | `app/bus/presence.cpp`, `app/sync/session_cursor.cpp`, broker `who` | p-who (rerouted), p-health (reported) + fix-who (reported) | per-tab pip lines are p-who; the health timeout as unknown is p-health | fix-who: fixture only | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P26 | bus/board/timers | A cut turn's message is returned with one RETURNED mark naming its sender; the return notice waits for the sender's conversation | #1012 | 1.0.22 | partial | `app/bus/bus.cpp`, `app/drivers/sessions.cpp` (RETURNED text exists) | n-drivers-turn (proposed) + row-26 (reported) | RETURNED text exists in sessions.cpp | row-26: FAIL: 10 fail, 5 pass | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P27 | bus/board/timers | `show sessions` and tab addresses `nexus-<ai>-<id>` / `nexus-<ai>-*`, with each tab's model and effort | #1134, #1213 | 1.0.50 (part), 1.0.60 | partial | `app/bus/addressing.cpp` (own `<ai>.<id>` forms only) | p-tab-address (reported), p-session-name (reported) + fix-session-name (reported), compat-p-tab-address (reported), fix-tab-address (reported), compat-p-session-name (reported) | app/bus/addressing.cpp has only <ai>.<id> forms; p-tab-address (0dc92590d) and p-session-name (7cb2c8c4d) ported the bus and broker halves; engine wiring for Stella | fix-session-name: FAIL 52/54 checks on base (built and run); compat run against the ports owed | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P28 | bus/board/timers | `nexus_asked` (scheduled questions round), `nexus_rough_edge` (durable, receipted, told when fixed), `nexus_source` (read the running build's source) | pre-split | 1.0.17 (at split) | partial | A7 broker, A2 records, S4 | p-asked (reported), p-rough-edge (reported), p-source (reported) + fix-asked (reported), fix-rough-edge (reported), fix-source (reported), compat-p-asked (reported), compat-p-rough-edge (reported), compat-p-source (reported) | all three ported on branches: p-asked 2638776cb, p-rough-edge ae0536583, p-source 4f206bcb8; engine wiring for Stella | fix-asked, fix-rough-edge, fix-source: FAIL on base: 0/44, 0/73, 1/73 (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P29 | bus/board/timers | Notes and attention per session: scheduled wakes and a notification's click go to their session | #968 (layers A9 names it) | 1.0.21 | partial | `app/bus/scheduler.cpp`, A11 | p-timers (reported) + row-29 (reported) | verify only: per-session wake routing; row-29 found the routing bug (bus.cpp ~1665); p-timers fixed it at b6518ec5b (row-29 fixture 11/13; 2 click cases need A11) | row-29: FAIL: a bare self-wake goes to the continuing session, not the session it was set in (author_session ignored, app/bus/bus.cpp ~1665); click cases MISSING | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P30 | window/client | The UI comes from the server: every linked window runs the server's client bundle (stamped in Hello, carried per link once the stamp differs); a hidden window takes it on the link's thread; loaded policy is validated while hidden | #1701, #1703, #1707 | 1.0.70, 1.0.71, 1.0.72 | missing | A10 `app/sync/server_sync.cpp`, `app/sync/window_sync.cpp`; A13 Starlark live reload of `game/views` | n-ui-bundle (proposed) + row-30 (reported) | decided: the mechanism may change (A13 live reload over A10), the behaviour does not: every linked window runs the server UI | row-30: FAIL/MISSING (A13 last-good passes) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P31 | window/client | `nexus_ui`: the person's UI layer changed by talking with an AI, live, validated, undoable (show, set, unset, undo, history) | #1034 | 1.0.22 | partial | A7 broker (not served), A10 `ui-layer.json` sync, `game/views/theme.star` | p-ui (reported) + fix-ui (reported), compat-p-ui (reported) | p-ui ported at 80b7e674f; engine wiring for Stella | fix-ui: FAIL 0/59 on base (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P32 | window/client | A refused live client-policy edit is said back to whoever applied it, draws nothing on screen, and names the setting | #998, #1041 | 1.0.21, 1.0.24 | missing | A13 `app/starlark/`, S3 | p-ui (reported) + row-32 (reported) | refusal said back to the editor is the nexus_ui validator path | row-32: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P33 | window/client | Sessions in a tab: several live sessions per AI (Command-N); session menu under the tab (Command-Up/Down, wraps, Command-Enter/Escape); every session named on the server (`/name`, bare `/name` answers, `/name clear`); the tab shows the AI's name only; Command-W archives (asks only when dirty); the opening prompt is hidden and leaves the session clean; per-session scroll and find state; switches are complete in their first frame | #934, #940, #941, #942, #944, #985, #996, #1003, #1011, #1021, #1022, #1024, #1027, #1029, #1047, #1049 | 1.0.18–1.0.23 | missing | A2 reads `kSessionNames`/`kSessionClean`/`kSessionArchived` (layers A2); A10 session records; `game/views/workspace.star` (session menu); `app/window/window_shell.cpp`; spec `docs/ui-spec/10-keys-behaviour-a.md` | p-session-name (reported), n-window-sessions (proposed) + row-33 (reported), fix-session-name (reported) | naming (/name, bare /name, /name clear) is p-session-name; Command-N/W, menu, per-session state are n-window-sessions | row-33: FAIL 8/99 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P34 | window/client | Load: Command-L and `/load` open the standard selector headed "Load Session"; archive asks "Archive <name>?" (Enter/Escape, no buttons) with the selection sound | #986, #1030, #1031, #1040, #1045, #1052 | 1.0.22–1.0.25 | missing | S3 command table, A11 selector, spec `docs/ui-spec/07-cards-menus-bars-b.md` | n-window-sessions (proposed) + row-34 (reported) |  | row-34: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P35 | window/client | Commands: `/account <email>` is the only account switch (`/select`, `/switch`, `/login` answer "Use /account"); `/model`, `/effort`, `/account` change only their session; `/help` (no hotkey); submitted commands recalled in history; the first Command-Enter with queued input wakes a busy AI | #973, #1060, #1035, #1046, #1056, #1063 | 1.0.20, 1.0.22, 1.0.24–1.0.26 | missing | S3 one command table (roadmap `v2-one-commands`), A8 | n-window-commands (proposed) + row-35 (reported) |  | row-35: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P36 | window/client | Prompt and transcript: paste or drop goes in as a quote, a lone pasted link goes in plain; person bubbles draw headings as the prompt did; nothing draws under the knight rider bar; locked table for `/` lines; still Disconnected outline; overlay fully opaque | #1039, #1048, #1032, #1055, #1023, #990 | 1.0.22–1.0.25, 1.0.21 | missing | `app/window/transcript.cpp`, `app/window/window_shell.cpp`, spec `05-prompt-entry.md`, `04-transcript.md` | n-window-prompt (proposed) + row-36 (reported) |  | row-36: RED: 10 heading cases fail | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P37 | window/client | An automatic model fallback (for example out of Fable credits) shows in the light blue switch bubble | #1837 | 1.0.72 | missing | `app/sync/session_cursor.cpp`, `app/window/transcript.cpp` | n-window-prompt (proposed) + row-37 (reported) |  | row-37: FAIL: S1-S4, W1-W4, Y1, L2/L3 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P38 | window/client | Session menu dots in the cursor colours: blue, red, grey | #1322 | 1.0.67 | missing | `game/views/workspace.star` (session menu) | n-window-sessions (proposed) + row-38 (reported) |  | row-38: FAIL: 14/14 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P39 | window/client | Client profile values: phone menu and back bar geometry; tap, drag and fling thresholds and tab drag intent; phone and tablet conversation widths from live policy; sign-in ownership messages from the profile | #1879, #1860, #1846, #1871 | 1.0.72 | partial | `game/prelude/ui.star`, `app/window/chrome.cpp` | n-window-chrome (proposed) | #1846 phone/tablet widths verified (chrome.cpp:431-447); #1879, #1860, #1871 missing | - | - |
| P40 | window/client | Narrow header tabs stay beside the clock, and the selected tab is revealed after resizing | #1911 | 1.0.72 | missing | `app/window/chrome.cpp` | n-window-chrome (proposed) + row-40 (reported) |  | row-40: FAIL: desktop and resize cases | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P41 | window/client | Mouse reports go to server terminal programs that request them (SGR, server-grid coordinates, orphan releases) | #1909 | 1.0.72 | missing | A11 terminal tabs, `core/window/` input | n-terminal (proposed) + row-41 (reported) |  | row-41: FAIL: no server terminal mouse reports (Python model 33/33) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch; row-41 guarded until its port supplies make_row41_terminal() |
| P42 | window/client | Per-dashboard CSS, script and panel fitting, selected by an optional stable `Dashboard.id` across tab renames; scripts locked to the profile | #1894 | 1.0.72 | missing | `game/views/workspace.star`, `game/sprint/dashboard.star`, `app/ui_kit/` | n-window-chrome (proposed) + row-42 (reported) |  | row-42: FAIL 68/68 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P43 | window/client | Commands run independently of staged files and uploads; mutations and goals wait behind an uploading prompt, queries pass; a stop cancels the stopped AI's in-flight sends | #1750 | 1.0.72 | missing | `app/window/window_shell.cpp`, A10 | n-window-commands (proposed) + row-43 (reported) |  | row-43: FAIL: 9/9 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P44 | window/client | Touch: hide mode and the model and effort pickers as account-menu rows; Android soft keyboard up, an attached hardware keyboard is the input, a finger drag scrolls | #878, #844 | 1.0.18 | missing | A11, `core/window/` (Android/iOS) | n-platforms (proposed) |  | - | - |
| P45 | window/client | A broken session's cursor goes red at once, with the recovery owed underneath | #987 | 1.0.21 | partial | `app/sync/session_cursor.cpp` | n-window-sessions (proposed) + row-45 (reported) | row-45: #987 core already holds in v2 (compute_activity checks crashed first); v1's Busy-when-work-about-to-run cases fail | row-45: core PASS; about 17 mismatches FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P46 | window/client | A session's output window state (scroll, find bar, open details) goes with the session | #1029 | 1.0.23 | missing | A11 `app/window/transcript.cpp`, A10 | n-window-sessions (proposed) + row-46 (reported) |  | row-46: FAIL: 1 of 9 pass | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P47 | window/client | One-symbol inline math draws as its character anywhere in a text step | #1206 | 1.0.58 | partial | `app/window/transcript.cpp` `render_math_unicode` (lacks `\gets`, `\leq`, `\geq`, `\neq`; `\le` corrupts `\leq`) | n-window-prompt (proposed) + row-47 (reported) | fix is open as v2 PR #2066 (aurora/inline-math-1206); land it | row-47: FAIL: 11/19 pass | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P48 | server/engine | `/merge`: the hub carries out a merge of an AI's sessions (start, wait on busy, summary pass, open the new session, fail and restore); `/close all` | #1209 | 1.0.59 | partial | A9/A10 session records, S3 command (roadmap rows `v2-merge-keeps-archived`, `v2-merge-close-all-stop` assume it exists) | p-merge (reported) + fix-merge (reported) | depends on P55 (at_ms); p-merge at 3470088ec (app/merge); P55 at_ms still missing | fix-merge: FAIL 0/74 on base; v1 check 54/54 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P49 | server/engine | `/restart` restarts the AI's driver cleanly, keeping the conversation (blank slate per v1 #1295) | pre-split | 1.0.17 (at split) | partial | A8 `app/drivers/sessions.cpp`, S3 | p-restart (reported) + fix-restart (reported), compat-p-restart (reported) | p-restart at f14e2f865, but compat FAIL: /restart does not clear what /stop clears (a queued prompt survives); needs a redo on p-stop's blank slate | fix-restart: FAIL on base (syntax compile only) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P50 | server/engine | A stop also clears the harness's own tasks and timers (driver ended at its first idle point, same session resumed on the next prompt); Claude durable crons and RemoteTrigger refused | #1301 | 1.0.65 (part) | partial | `app/drivers/sessions.cpp`; roadmap `t-v2-stop-clears-harness-later` (todo; its row still says "open") | p-stop (reported) + fix-stop (reported) | p-stop at 5640947d1 ported the blank slate and stay-stopped; the harness-side clearing of its own tasks/timers (#1301) is not claimed | fix-stop: syntax compile only | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P51 | server/engine | Driver stderr never lands in retirement notices after a server swap; partial log lines are drained before swap and rollback exec | #1979 | 1.0.72 | missing | `core/supervisor/`, `app/engine/engine_main.cpp` (log relay) | n-server (proposed) + row-51 (reported) |  | row-51: 0 passed, 19 MISSING (run on amd-2) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P52 | server/engine | Automatic config pushes are deferred during macOS background startup | #1764 | 1.0.72 | missing | A12 `app/edges/` (config repo), S5 | n-server (proposed) + row-52 (reported) |  | row-52: FAIL 5/5 (compiled and run standalone on amd-2) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P53 | server/engine | Config writes are refused when committed journal bytes are missing; a restored history can be retried | #1841 (part) | 1.0.72 | missing | A2 `app/store/journal.cpp`, S5 `game/fleet/records.star` | n-server (proposed) + row-53 (reported) | row-53: v2 silently recreates a missing log or truncates a short one, losing committed history: a data-loss bug, not only a missing check | row-53: FAIL: 4 damage cases; controls pass | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P54 | server/engine | Housekeeping runs at most once across swaps; the swapped-to image adopts the running pass by its status | #1043 (layers A6 names it) | 1.0.21 | partial | `app/jobs/housekeep.cpp` | n-server (proposed) + row-54 (reported) | verify only: housekeep.cpp exists | row-54: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P55 | server/engine | Every store entry keeps when it was stored (`at_ms`), stamped by the hub, so `/merge` can order sessions' entries by time | aa0bcece4 (inside #1209) | 1.0.59 | missing | A2 `app/store/store.cpp` (no `at_ms` at `ab213fd2`; the bus has its own) | n-server (proposed) + row-55 (reported) | p-merge needs it; A2 store is outside p-merge paths | row-55: FAIL 3, PASS 2 | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P56 | policy/config | Every AI commits under its own git identity: `GIT_AUTHOR_*`/`GIT_COMMITTER_*` from `startup.git_name`/`git_email` (defaults: capitalised name, `<name>@<domain>`), on every harness; a bad address refuses the start | #2049 | 1.0.72 | missing | S2 `game/policy/credentials.star`, A8 `app/drivers/wall_spec.cpp` (env), A4 `app/users/` | n-git-identity (proposed) |  | - | - |
| P57 | policy/config | git-connect reaches a second git host (a closed list of hosts, the AI's own alias, the home may leave GitHub); per-AI extra repo routes per host (owner/name or owner wildcard), matched exactly | #1338, 6e32fe0a | 1.0.68, 1.0.69 | missing | S2 `game/policy/ssh_github.star`, A7 `app/broker/ssh_github.cpp`, A12 `app/edges/git.cpp` | n-git-identity (proposed) |  | - | - |
| P58 | tools | Packaged fleet plays pinned to nova-tools v2.0.123: `admin-login`, `ai-logins`, `ai-users-macos` plays; tailnet ACL as `tailscale-acl.hujson` | #1445 | 1.0.70 | missing | S6 `game/fleet/orchestrator.star`, `game/prelude/pins.star`, A12 `app/edges/plays_runner.cpp` | p-fleet (parked) |  | - | - |
| P59 | tools | The staged fleet controller's Python tree and private uv copy are verified against independent SHA-256 pins | #1841 (part) | 1.0.72 | missing | A12 `app/edges/plays_runner.cpp`, `game/prelude/pins.star` | p-fleet (parked) |  | - | - |
| P60 | tools | `nexus_discord`, with `nexus_bsky` #1068 and `nexus_mail` #1069 (rows `v2-*-tool`; code in `app/broker/social_services.cpp`) | #1070 | 1.0.33 (by name) | partial | A7 | p-net-creds (parked) | C++ tools exist; no production TLS or credential path | - | - |
| P61 | tools | Native `nexus_cairn`, `nexus_roadmap`, `nexus_reserve`, `nexus_config` and `nexus_registry` (today bridged to nova-* binaries) | pre-split | 1.0.17 (at split) | partial | S4 `game/tools/*.star`, S5 | p-cairn (reported), p-roadmap (reported), p-reserve (reported), p-registry (reported) + fix-roadmap (reported), fix-cairn (reported), fix-reserve (reported), fix-registry (reported), compat-p-registry (reported) | served today as bridges to nova-* binaries; ported on branches: registry b57fdfc3a, cairn 4cb211d29, roadmap 32be958fb, reserve c1cbb50d5 (reserve routing in the Stella patch); two found the --as bridge bug | fix-roadmap, fix-cairn, fix-reserve, fix-registry: FAIL on base: roadmap 6/53/1, cairn 6/49/15, reserve 0/74, registry 0/83 (built and run) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P62 | tools | `nexus_sandbox run` with no read or write runs a probe cold in the AI's work directory (read only) | #930 | 1.0.18 | partial | A7 broker bridge, A5 | p-sandbox (reported) + fix-sandbox (reported), compat-p-sandbox (reported) | bridged to nova-sandbox; the work-directory default is unproven on v2; p-sandbox ported at 3d67e23d4 (bridge --as bug fixed) | fix-sandbox: FAIL on base: 106 of 197 checks | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P63 | platforms | iOS: the device's ssh key lives in the Keychain, this device only, moved from its file as the same key | #1914 | 1.0.72 | missing | `core/link/bootstrap.cpp`, `core/platform/` (Apple) | n-platforms (proposed) |  | - | - |
| P64 | platforms | Mobile link: files synced before and after atomic replacement; an exact saved host pin across SSH key types; a short caption naming only the failing step | #1777, #1767, #1855 | 1.0.72 | missing | `core/link/bootstrap.cpp`, `core/link/session.cpp` | n-platforms (proposed) |  | - | - |
| P65 | platforms | Linux: setup and the window agree on the global hotkey's owner | #1859 | 1.0.72 | missing | `core/window/linux.cpp`, setup | n-platforms (proposed) + row-65 (reported) |  | row-65: v1 control PASS; v2 FAIL (no core/window/hotkey_owner.h) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P66 | platforms | iOS: long emails stay inside the account card; the Server dialog says what to type in one sentence with a whole example; the approved app icon on every platform | #976, #979, #970 | 1.0.21, 1.0.19 | missing | A11, `core/cmake/` packaging | n-platforms (proposed) |  | - | - |
| P67 | platforms | The sync moved v2's Prax `fork` pin to 77764d7c (from fd5c91c6): UIKit and Android hardware keyboard as the input, macOS modifier repeat; the `main` pin da2c9c6d (the fork's main) has none of the four | — (Prax fork commits 84f3f94d, bcbb0269, c99549fe, 77764d7c) | 1.0.73 (pin moved by the sync) | missing | `cmake/prax.cmake` (`nexus_prax_url_main`), the fork's `main` | n-platforms (proposed) + row-67 (reported) | Prax fork main pin; outside the nexus repo | row-67: FAIL: 4 of 4 commits absent from the main pin (run on the Studio); negative control passes | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P68 | security | A configured wall root that is, or passes through, a link holds nothing; grants are judged as they resolve; the floor (`~/.ssh`, `~/.nexus` except a read of its builds, `~/.config/nova-bus`, credential stores) is never granted whatever the root; openat2 on Linux | #1861 | 1.0.72 | missing | `app/wall/policy.cpp` (`wall_floor`, `realpath` walk), `app/wall/linux.cpp` | n-wall (proposed) + row-68 (reported) | baseline said covered; sync worker disputed it (realpath grants the target) | row-68: FAIL (15 of 27 written cases pass) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P69 | security | macOS profile drops the `com.apple.SecurityServer` Mach lookup (keeps trustd); `/dev/shm` loses execute; a linked `resolv.conf` grants only the resolved file, and nothing under net-deny | #1823 | 1.0.72 | missing | `app/wall/policy.cpp` (allows SecurityServer near line 1770; `/dev/shm` rule near line 1940), `app/wall/linux.cpp` `detect_resolver_dir` | n-wall (proposed) + row-69 (reported) | row-69 fixture covers the Darwin part only; the Linux parts need their own | row-69: FAIL: SecurityServer at policy.cpp:1770 (Darwin part only) | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P70 | security | Team-signed renderer updates require macOS library validation; the mapped CodeDirectory is checked before activation, and unvalidated reloads are refused | #1778 | 1.0.72 | missing | A1 `app/runtime/loader.cpp`, `core/cmake/macos_signing.cmake` | n-wall (proposed) + row-70 (reported) |  | row-70: FAIL | yes on rowan/v2w-parity-integration f410be3a3 (one tests/behaviour/v1-parity/CMakeLists.txt); not on any card branch |
| P71 | security | `nexus_ask_secret`: ask the person, in the masked dialog, to paste a secret for a linked account; returns stored or refused: reason; the value never crosses the tool | pre-split (roadmap `fn-parity-secret` is a v1 row) | 1.0.17 (at split) | partial | A7 broker (not served), A3 vault, `app/window/secret_dialog.cpp` (dialog exists) | p-ask-secret (parked) | secret_dialog.cpp exists; tool not served | - | - |
| t-v2-retire-session-open | roadmap task | Only the person creates sessions; nexus_session_open retired | #1136 |  | missing | app/broker/mcp_server.cpp (still serves nexus_session_open) | n-window-sessions (proposed) |  | - | - |
| t-v2-provider-notices | roadmap task | Provider notices: Antigravity credit sentences as the red account bubble; Codex revoked network permission as its own cause | #1130, #1133 |  | missing | app/drivers/adapters.cpp, sessions.cpp | p-notices (reported) |  | - | - |
| t-v2-turn-boundary-order | roadmap task | Person corrections keep order across turn boundaries; no delivery notice before late reply text; beforePrompt | #1127, #1128, #1131, #1154 |  | missing | app/drivers/sessions.cpp | n-drivers-turn (proposed) |  | - | - |
| t-v2-api-key-trim | roadmap task | API_KEY saves trim clipboard padding; other secrets keep their bytes | #1132 |  | missing | A3 vault, app/window/secret_dialog.cpp | p-secrets (parked) | set-dialog path | - | - |
| t-v2-fd-budget | roadmap task | Drivers and fleet jobs get a 262144 open-file budget | #1133 |  | missing | A5 app/wall/, A7 ssh jobs | n-wall (proposed) |  | - | - |
| t-v2-codex-account-budget | roadmap task | Codex max_concurrent_turns: one arrival-ordered budget per account | #1135 |  | missing | A2, app/drivers/adapters.cpp | n-drivers-turn (proposed) |  | - | - |
| t-v2-macos-tcc-reset | roadmap task | Upgrade from ad-hoc signing resets per-folder TCC grants | #1106, #1125 |  | missing | core/cmake/macos_signing.cmake, LaunchAgent | n-install (proposed) |  | - | - |
| t-v2-fleet-vault-job | roadmap task | nexus_ssh private run: one vault secret to an approved process on any registered fleet member | #1129 |  | missing | A3, app/broker/ (ssh) | p-ssh (parked) | fleet-name resolution is p-ssh; the vault private run may need its own card after p-ssh reports | - | - |
| t-v2-merge-close-all-stop | roadmap task | /merge and /close all stop busy sessions at once and persist dropped/stopped lists | #1209, #1293, #1302 |  | partial | A2, A8, A9 | p-merge (reported) | p-merge 3470088ec | - | - |
| t-v2-merge-keeps-archived | roadmap task | A merge never revives its source sessions | #1240, #1242 |  | partial | A9 | p-merge (reported) | p-merge 3470088ec | - | - |
| t-v2-session-model-effort | roadmap task | Each tab session's model and effort in show sessions and who | #1213 |  | partial | A9 | p-session-name (reported) | p-session-name lists model/effort as host words; catalog resolution left | - | - |
| t-v2-no-self-delivery | roadmap task | Tab-addressed sends never deliver back to the sender | #1170 |  | partial | app/bus/addressing.cpp | p-tab-address (reported) | p-tab-address at 0dc92590d (compat PASS); engine wiring for Stella | - | - |
| t-v2-stop-blank-slate | roadmap task | Every stop is the blank slate: queue, steers, timers, declarations, sub-agents dropped; context kept | #1219, #1223, #1295 |  | partial | A2, A8, A9 | p-stop (reported) | p-stop at 5640947d1 | - | - |
| t-v2-stop-all-last-tab | roadmap task | /stop all and last-tab close are the blank slate; one tab of several stops only its turn | #1219, #1223, #1295 |  | missing | A9, A11 | p-stop (reported) |  | - | - |
| t-v2-stay-stopped | roadmap task | A stopped AI stays stopped: durable stopped state, held mail and wakes, the person first | #1272, #1295 |  | partial | A2, A8, A9 | p-stop (reported) | p-stop at 5640947d1 | - | - |
| t-v2-grey-pip | roadmap task | Stop means grey: one pip rule | #1219, #1272 |  | partial | A10 session_cursor, A11 | p-stop (reported) | p-stop at 5640947d1 (cursor flag bit 13) | - | - |
| t-v2-fresh-drops-declarations | roadmap task | A fresh conversation drops old declarations; finished nexus_ssh jobs released | #1219 |  | missing | A6, A9 | p-own (reported) |  | - | - |
| t-v2-new-terminal-close | roadmap task | /new, /terminal and /close in any AI prompt; last close is /clear | #1207 |  | missing | A11, S3 | n-window-commands (proposed) |  | - | - |
| t-v2-slash-any-send-key | roadmap task | Every slash command runs on Enter, Command-Enter, Command-Shift-Enter | #1214 |  | missing | S3 | n-window-commands (proposed) |  | - | - |
| t-v2-tab-wrap | roadmap task | Tab row Left/Right wrap | #1222 |  | missing | S3 | n-window-chrome (proposed) |  | - | - |
| t-v2-one-selection-dialog | roadmap task | One selection dialog, no toolkit dialogs, with a guard | #1225 |  | missing | A11 | n-window-chrome (proposed) |  | - | - |
| t-v2-reload-after-closed-load | roadmap task | A reload after a closed load shows the session | #1204 |  | missing | A9, A11 | n-window-sessions (proposed) |  | - | - |
| t-v2-terminal-undo-close | roadmap task | Terminals: undo close with Command-Shift-T | #1051 |  | missing | A11 | n-terminal (proposed) |  | - | - |
| t-v2-held-blank-line | roadmap task | Held messages joined by a blank line | #1146 |  | missing | A11 | n-window-prompt (proposed) |  | - | - |
| t-v2-large-pasted-images | roadmap task | Pasted images scaled to fit, never refused | #1216 |  | missing | A8, A11 | n-window-prompt (proposed) |  | - | - |
| t-v2-window-audit-fixes | roadmap task | Window robustness fixes from the v1 12-08 audit | #1193, #1195, #1196, #1197, #1198 |  | missing | A10, A11 | n-window-chrome (proposed) |  | - | - |
| t-v2-usage-card-locked | roadmap task | The usage card is locked: Usage x% used; Claude Weekly and Fable only | #1139, #1153, #1177 |  | partial | S3, A11 | p-usage (reported) | p-usage at 1144e4edb (unmerged) | - | - |
| t-v2-usage-never-waits | roadmap task | /usage answers when the lookup ends, never with a wait notice | #1019, #1156 |  | missing | A8, A10 | p-usage (reported) |  | - | - |
| t-v2-overdue-timers-one-turn | roadmap task | Overdue one-shot timed messages delivered together in one turn | #1138 |  | partial | app/bus/scheduler.cpp | p-timers (reported) | p-timers b6518ec5b | - | - |
| t-v2-who-children | roadmap task | who: children folded by label and named by session | #1141, #1176 |  | missing | app/bus/presence.cpp | p-who (rerouted) |  | - | - |
| t-v2-friend-notes-collapse | roadmap task | Friend notes: one line for a friend's repeated outages | #1142 |  | missing | A9 | p-notices (reported) |  | - | - |
| t-v2-bus-status-both | roadmap task | nexus_bus_status: text and taking together | #1171 |  | missing | A9 | p-who (rerouted) |  | - | - |
| t-v2-return-brief | roadmap task | Return brief: why the turn ended, stale declarations folded, other conversations listed | #1172 |  | missing | A8, A9 | n-drivers-turn (proposed) |  | - | - |
| t-v2-own-release-ended-work | roadmap task | nexus_own release accepts ended-work-<n> | #1168 |  | partial | A6, A9 | p-own (reported) | p-own at 849438c92 | - | - |
| t-v2-house-receipt | roadmap task | House messages delivered under their own receipt | #1160 |  | partial | A9 | n-server (proposed) | p-rough-edge ported the tell half at ae0536583 | - | - |
| t-v2-fable-catalog | roadmap task | Claude catalog: Fable as fable; a catalog format stamp refreshes old caches | #1140, #1164 |  | missing | app/drivers/adapters.cpp | n-drivers-claude (proposed) |  | - | - |
| t-v2-claude-oauth-check | roadmap task | Claude OAuth settings read per CLI release, checked before a harness update is kept | #1158 |  | missing | A8 | n-drivers-claude (proposed) |  | - | - |
| t-v2-claude-resume-notfound | roadmap task | Claude: a lost --resume id never hangs the first turn | #1183 |  | missing | A8 | n-drivers-claude (proposed) |  | - | - |
| t-v2-kept-host-tool-calls | roadmap task | Kept hosts: sub-agent tool calls never interrupted; harness cancels honoured | #1165, #1166, #1180 |  | missing | A8 | n-drivers-turn (proposed) |  | - | - |
| t-v2-child-counts | roadmap task | Child counts: stalled and disowned sub-agents, results given once | #1173, #1174, #1175, #1184 |  | missing | A8, A10 | n-drivers-turn (proposed) |  | - | - |
| t-v2-antigravity-edges | roadmap task | Antigravity: nexus tool calls are progress; string arguments; send peer field | #1178 |  | missing | A8 | n-drivers-agy (proposed) |  | - | - |
| t-v2-antigravity-verify | roadmap task | Antigravity: Verify your account link shown; HTTPS trust fixed | #1215 |  | missing | A8 | n-drivers-agy (proposed) |  | - | - |
| t-v2-agy-g1-credits | roadmap task | Antigravity C++ parity: useG1Credits, --cli_dir_name=., fallback credits, 24h sweep | #1065, #1071, #1072, #1124 |  | partial | app/drivers/adapters.cpp | n-drivers-agy (proposed) | roadmap :doing | - | - |
| t-v2-muse-fixes | roadmap task | Muse: setModel model struct (and the wonder default, P18) | #1211, #1217 |  | missing | A8 | n-drivers-muse (proposed) |  | - | - |
| t-v2-sentence-cut | roadmap task | Sub-agent summaries cut at a sentence end | #1169 |  | missing | A8 | n-drivers-turn (proposed) |  | - | - |
| t-v2-project-tools | roadmap task | Project tools: failure cause, room cleanup, python3 in the wall, copy folders and modes | #1167, #1181, #1182 |  | missing | A5, A8 | n-wall (proposed) |  | - | - |
| t-v2-git-grant-close | roadmap task | Git grant: bounded close, stuck ssh killed | #1189 |  | missing | A7 app/broker/ssh_github.cpp | n-git-identity (proposed) |  | - | - |
| t-v2-offduty-goal-order | roadmap task | Off duty: the goal mark moves with the prompt that goes first | #1190 |  | missing | A8 | p-duty (reported) | held-message ordering | - | - |
| t-v2-server-audit-fixes | roadmap task | Server robustness fixes from the v1 12-08 audit | #1159, #1185, #1186, #1187, #1188, #1191, #1192 |  | missing | A6, A8, A9, S4 | n-server (proposed) |  | - | - |
| t-v2-install-audit-fixes | roadmap task | Install, setup, supervise and handover robustness fixes from the v1 audit | #1161, #1199, #1200, #1201, #1202 |  | missing | core L7, L9 | n-install (proposed) |  | - | - |
| t-v2-tcc-preflight | roadmap task | macOS privacy preflight before opening an AI's directory in a guarded place | #931 |  | missing | A5, A11 packaging | n-install (proposed) |  | - | - |
| t-v2-device-flow-at-once | roadmap task | Device-flow sign-in starts the CLI at once | #943 |  | missing | A3, A8 | n-signin (proposed) |  | - | - |
| t-v2-swap-after-archive | roadmap task | Swap after an archived session ends no other driver | #999 |  | missing | core L7, A8 | n-server (proposed) |  | - | - |
| t-v2-board-attachments-confined | roadmap task | Board attachments confined to the posting AI's directories | #1013 |  | partial | A5, A9 | p-board (reported) | p-board 899f590f4 checks attachments v1's way (path, no-follow open, copy fences) | - | - |
| t-v2-walled-refusal-way-out | roadmap task | A walled refusal names the way out | #1017 |  | missing | A5 | n-wall (proposed) |  | - | - |
| t-v2-deploy-window-first | roadmap task | Deploy restarts the window onto the new app before applying its settings | #1042 |  | missing | A11, core L7 | n-install (proposed) |  | - | - |
| t-v2-client-hardening | roadmap task | Client, Android and watch hardening from v1.0.29 | #846, #975, #977, #1064 |  | missing | A11, core/window | n-platforms (proposed) |  | - | - |
| t-v2-one-client-home | roadmap task | One client home load for desktop, iOS and Android (Android drafts kept) | #1000 |  | missing | A11 | n-platforms (proposed) |  | - | - |
| t-v2-version-and-hello | roadmap task | Version and build identity: manifest versions, Hello.version, nexus_version | #1065, #1124 |  | partial | A1, A7, A10 | p-health (reported) | roadmap :doing | - | - |
| t-v2-availability-and-health | roadmap task | Collaborator availability pushes, resetAt credit auto-wakeup, SessionMeter health | #1071, #1072, #1092, #1124 |  | partial | A8, A9, A10, S4 | p-health (reported) | roadmap :doing; friend-alert half overlaps p-notices | - | - |
| t-v2-ended-work | roadmap task | Durable ended-work driver job-tree notices across swaps and restarts | #1015, #1066, #1072, #1124, #1267 |  | partial | A2, A6, A8 | p-own (reported) | roadmap :doing | - | - |
| t-v2-wall-broker-hardening | roadmap task | Sandbox, wall and broker parity through v1.0.35 | #1067, #1085, #1253, #1270, #1281, #1288 |  | partial | A5, A7, S2 | n-wall (proposed) | roadmap :doing | - | - |
| t-fa-hook-kept | roadmap task | nexus_sprint: an AI's sprint hook survives a real server restart | #933 |  | partial | S8 | p-ws-tools (reported) | v1-area row; p-ws-tools ported the hook rules (SprintHook.tla OnlyTheAIHooks); the survive-a-restart proof is not claimed | - | - |
| t-linux-needs-sandbox-first | roadmap task | Linux: say a harness needs the sandbox before asking for its login | #945 |  | missing | A8 sign-in | n-signin (proposed) | v1-area row | - | - |
| t-linux-setup-undo-lines | roadmap task | Linux setup: undo lines; the first ten minutes | #991, #995 |  | missing | setup (core L9) | n-install (proposed) | v1-area row | - | - |
| t-android-links-browser | roadmap task | Android: links open in the device's browser | #870 |  | missing | core/window (Android) | n-platforms (proposed) | v1-area row | - | - |
| A1780 | Aurora MISSING | One wake vocabulary for the driver codebases (v2: no shared wake-prompt vocabulary in app/drivers) | #1780 |  | missing | app/drivers/ | n-drivers-turn (proposed) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1783 | Aurora MISSING | One tool-deadline definition (v2: a fixed 5000 ms bridge deadline, app/engine/engine.h:59) | #1783 |  | missing | app/engine/engine.h (for Stella) | n-server (proposed) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1870 | Aurora MISSING | Session life model: load/work/archive flag (v2 models/SessionLife.tla lacks it) | #1870 |  | missing | models/SessionLife.tla | c-models (running) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1888 | Aurora MISSING | Return-summary handling in the pass walk | #1888 |  | missing | tests/server/pass_walk.cpp, A9 | n-server (proposed) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1713 | Aurora MISSING | Shared secret-dialog case fixtures (ask_secret_cases.json) | #1713 |  | missing | app/broker tests | p-ask-secret (parked) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1731 | Aurora MISSING | Server-swap test machinery | #1731 |  | missing | core/supervisor/ tests | n-server (proposed) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| A1710 | Aurora MISSING | Link/swap test machinery | #1710 |  | missing | core/link/ tests | n-server (proposed) | Aurora c6b692964 verdict; the sync list had it as no port | - | - |
| S1 | pre-split surface | nexus_health and nexus_version answer as v1 does | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp (served) | p-health (reported) | p-health at a064a751f; fix-health 73 fail on base | - | - |
| S2 | pre-split surface | nexus_sprint, nexus_tools, nexus_go_cache_clean, nexus_registry help as passthroughs | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp (bridged) | p-ws-tools (reported) | p-ws-tools at 4bd4cad1d (no engine wiring needed) | - | - |
| S3 | pre-split surface | nexus_secrets: names, init, seat add/list/remove, set dialog, grant, exec with only and masked output | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp, A3 vault | p-secrets (parked) |  | - | - |
| S4 | pre-split surface | nexus_ssh: fleet-name resolution, argument building, refusal of non-fleet names | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/ (ssh) | p-ssh (parked) |  | - | - |
| S5 | pre-split surface | nexus_sandbox run/check/probe/help, read/write, netDeny/netAllow, gpu | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp (bridged), A5 | p-sandbox (reported) | p-sandbox at 3d67e23d4; fix-sandbox fails 106/197 on base | - | - |
| S6 | pre-split surface | nexus_fleet plays/show/check/rented/up and play names, admin or fleet.run gating | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp (bridged), A12 | p-fleet (parked) |  | - | - |
| S7 | pre-split surface | nexus_own declare/release/list | pre-split (v1.0.17) | 1.0.17 | partial | app/broker/mcp_server.cpp (served), A6 ledger | p-own (reported) | p-own at 849438c92; fix-own 24/26 | - | - |
| S8 | pre-split surface | /usage: percent only, no paid-usage notices | pre-split (v1.0.17) | 1.0.17 | partial | S3 command, A8 meter | p-usage (reported) | p-usage locked card at 1144e4edb; fix-usage fails 0/31 on base | - | - |
| G1 | flip guard | A v1-configured build directory (WSL2, and the Linux housekeep-* hosts building /home/nova/nexus/build/nexus-server) is refused at configure without -DNEXUS_V1_LEGACY, instead of turning silently into a v2 build that leaves a stale nexus-server behind | - |  | missing | top-level CMakeLists.txt (before option(NEXUS_V1_LEGACY)), cmake/tests/ beside v2_target_guard_test.cmake | n-legacy-guard (proposed) | from cov-windows.md finding 4, which carries the exact patch; owed before v2 becomes main's default | - | - |
| G2 | flip guard | The v1 CI guard for a vanished macOS SDK in a build directory (#2057) reaches v2 build directories | #2057 |  | missing | .github/ (a macos-stale-sdk.sh DIR step for v2 jobs) | n-macos-ci (proposed) | cov-macos C2: #2057 is in the sync but only v1 jobs use .github/actions/nexus-build | - | - |
| F1 | v2 finding | Bus double delivery past the 10-minute lease (v2 finding H3) | - |  | v2 bug: fixed on p-bus-lease 8568a7c39 (unmerged) | app/bus/ delivery (engine.cpp parts go to Stella) | p-bus-lease (reported) | status wording still differs from v1 (9 fixture steps) | - | - |
| F2 | v2 finding | Bus state as one ever-growing blob (v2 finding H6) | - |  | v2 bug: fixed on p-bus-blob 1ecc0b04a (unmerged) | app/bus/ store | p-bus-blob (reported) | retention test 1284/1284 | - | - |
| F3 | v2 finding | host_has_grant always answers yes (drivers C2) | - |  | v2 bug | app/engine/engine.cpp, app/starlark/ | p-secrets (parked) |  | - | - |
| F4 | v2 finding | nexus_ssh command lines rejected by OpenSSH (fable H8) | - |  | v2 bug: fixed by #1290 (in base) per p-ssh; ssh -G check on OpenSSH 10.5 not done | app/broker/ (ssh) | p-ssh (parked) |  | - | - |
| F5 | v2 finding | bsky/mail/discord/github have no production TLS or credential path (whole H3, fable H16) | - |  | v2 bug | app/broker/social_services.cpp transport | p-net-creds (parked) |  | - | - |

## Proposed new cards (rows no running card covers)

| card | what | paths | rows | done check |
|---|---|---|---|---|
| n-drivers-claude | Claude adapter parity since the split | app/drivers/adapters.cpp (Claude parts), app/drivers/wall_spec.cpp (--resume), app/drivers/tests/ | P3, P6, P10, t-v2-fable-catalog, t-v2-claude-oauth-check, t-v2-claude-resume-notfound | A drivers test table with one case per row (P3, P6, P10 label, fable-catalog, oauth-check, resume-notfound) fails on e7a726da4 and passes on the branch |
| n-drivers-grok | Grok adapter parity (billing, 20 KB cap) | app/drivers/adapters.cpp (Grok parts), app/drivers/tests/ | P11, P12 | A Grok fixture with the billing "Internal error" sets out of credits; a 30 KB MCP result arrives cut at 20 KB with the marker; a refused call names the tool |
| n-drivers-agy | Antigravity adapter parity | app/drivers/adapters.cpp (Antigravity parts), app/drivers/wall_spec.cpp render_antigravity_settings_json, app/drivers/tests/ | P2, t-v2-antigravity-edges, t-v2-antigravity-verify, t-v2-agy-g1-credits | wall_spec test: mcp(*) in ask, not deny; adapter cases for the edges/verify/g1 rows pass |
| n-drivers-muse | Muse adapter parity | app/drivers/adapters.cpp (Muse parts), app/drivers/sessions.cpp sign-in grant check, app/drivers/tests/ | P7, P8, P18, t-v2-muse-fixes | wonder resolves to muse-wonder-1.0 at medium; one image encoding for prompt, steer and MCP result; one grant check per sign-in attempt |
| n-drivers-turn | Turn lifecycle parity in sessions.cpp (errors, notices, order, children) | app/drivers/sessions.cpp, app/drivers/protocol.h, app/drivers/tests/ (not engine.cpp) | P4, P5, P9, P13, P14, P26, t-v2-turn-boundary-order, t-v2-codex-account-budget, t-v2-return-brief, t-v2-kept-host-tool-calls, t-v2-child-counts, t-v2-sentence-cut, A1780 | One test per row: adapter exception text and next turn served; restart notice only after a real restart; no server line in the transcript; corrections in order; Codex per-account budget; sentence cut; child counts |
| n-signin | Sign-in and account flow parity | app/drivers/sessions.cpp sign-in, A3 account flow, A11 account card | P15, t-v2-device-flow-at-once, t-linux-needs-sandbox-first | Deadline starts only after a window claims the sign-in; un-enrolled pick starts sign-in; device flow starts the CLI at once; Linux says sandbox first |
| n-window-sessions | Sessions in a tab | A10 session records, game/views/workspace.star, app/window/window_shell.cpp, app/sync/session_cursor.cpp | P33, P34, P38, P45, P46, t-v2-retire-session-open, t-v2-reload-after-closed-load | Window test: Command-N twice, Command-Down steps, Command-W archives a clean one silently, Command-L loads it back; menu dots blue/red/grey; broken session red at once |
| n-window-commands | One slash-command table | game/views (command table, S3), app/window/window_shell.cpp | P17, P35, P43, t-v2-new-terminal-close, t-v2-slash-any-send-key | /select x refused with the /account hint; /model in session 2 leaves session 1; /agents lists children; /usage runs past a pending upload while /goal waits |
| n-window-prompt | Prompt and transcript parity | app/window/transcript.cpp, app/window/window_shell.cpp (prompt), game/views | P36, P37, P47, t-v2-held-blank-line, t-v2-large-pasted-images | Paste is a quote, a lone URL plain; nothing overlaps the bar; fallback shows in the switch bubble; $a \leq b$ renders a ≤ b (land #2066); held messages joined by a blank line |
| n-window-chrome | Window chrome, profile values and the v1 window audit | app/window/chrome.cpp, game/prelude/ui.star, game/views/workspace.star, game/sprint/dashboard.star | P39, P40, P42, t-v2-tab-wrap, t-v2-one-selection-dialog, t-v2-window-audit-fixes | Narrowing keeps the selected tab visible beside the clock; profile overrides change gesture thresholds; dashboard style survives a rename; tab row wraps |
| n-terminal | Terminal tabs | A11 terminal tabs, core/window input | P41, t-v2-terminal-undo-close | A terminal with ?1006h gets SGR reports in grid coordinates; Command-Shift-T reopens a closed terminal |
| n-ui-bundle | The server's UI on every linked window | app/sync/server_sync.cpp, app/sync/window_sync.cpp, A13 reload of game/views | P30 | A hidden remote window with an old stamp takes the bundle; a bad bundle is refused and the last good kept |
| n-server | Server, store and supervisor fixes | app/store/ (at_ms, journal), core/supervisor/, app/jobs/housekeep.cpp, app/edges/ (config push), app/bus/ house receipt (not engine.cpp) | P51, P52, P53, P54, P55, t-v2-house-receipt, t-v2-server-audit-fixes, t-v2-swap-after-archive, A1783, A1888, A1731, A1710 | Store entries carry increasing at_ms and an old store loads; a truncated journal refuses the write; one housekeeping pass across a swap; no stderr in a retirement notice |
| n-git-identity | Per-AI git identity and git hosts | game/policy/credentials.star, game/policy/ssh_github.star, app/drivers/wall_spec.cpp (env), app/broker/ssh_github.cpp, app/edges/git.cpp | P56, P57, t-v2-git-grant-close | Two AIs commit as two authors; a bad git_email refuses the start; a second host with per-AI routes passes listed and refuses unlisted repos; a stuck git grant is killed |
| n-wall | Wall hardening since the split | app/wall/policy.cpp, app/wall/linux.cpp, app/drivers/wall_spec.cpp, app/runtime/loader.cpp | P16, P68, P69, P70, t-v2-fd-budget, t-v2-project-tools, t-v2-walled-refusal-way-out, t-v2-wall-broker-hardening | A root through a link grants nothing; no SecurityServer lookup; /dev/shm without exec; resolver file only; a foreign-team module reload refused; fd budget 262144; Grok/agy walled on Linux |
| n-install | Install, setup and macOS privacy | core/cmake/, setup, LaunchAgent packaging, core L7/L9 | t-v2-macos-tcc-reset, t-v2-install-audit-fixes, t-v2-tcc-preflight, t-v2-deploy-window-first, t-linux-setup-undo-lines | Ad-hoc to signed upgrade resets TCC grants; preflight before a guarded directory; deploy restarts the window first; Linux setup undo lines |
| n-platforms | Mobile, Linux hotkey and the Prax pin | core/link/, core/platform/, core/window/ (iOS, Android, Linux), cmake/prax.cmake | P44, P63, P64, P65, P66, P67, t-v2-client-hardening, t-v2-one-client-home, t-android-links-browser | iOS key migrates to the Keychain with the same fingerprint; a changed host key type is refused against the pin; one hotkey owner; Prax main pin contains 77764d7c |
| n-macos-ci | cov-macos C1 and C2: run the engine tests on a Mac per commit; port #2057 to every v2 build directory | .github/workflows/v2-unified.yml, .github/macos-stale-sdk.sh | G2 | A v2 macOS job runs the 17 engine tests; a build dir naming a missing SDK is wiped before configure (cov-macos.md C1, C2) |
| n-legacy-guard | Refuse a v1-configured build directory without the legacy flag | CMakeLists.txt (top, before option(NEXUS_V1_LEGACY)), cmake/tests/ (a -P test). If CMakeLists.txt is Stella's at merge time, the patch goes to her | G1 | A -P test: a cache with NEXUS_WINDOW_LOGIC and no NEXUS_V1_LEGACY fails configure with the message; with -DNEXUS_V1_LEGACY=ON it configures; a fresh directory configures v2 |

## Present in v2 already

Feature rows: none. PRs: #1298 (app/window/transcript.cpp quote_image_into_draft, copy_image_at_original_resolution), #1330 (app/edges/commit_identity.{h,cpp}), #1061 (app/drivers/harness_update.{h,cpp}), #1062 (app/drivers/harness_update.{h,cpp}), #982 (app/wall/ push guard), #980 (app/wall/ per-AI TMPDIR), #1014 (app/broker/mcp_server.cpp: no timeoutSeconds maximum), #984 (app/broker/mcp_server.cpp: no timeoutSeconds maximum), #1025 (app/drivers/wall_spec.cpp clamp_max_subagents), #972 (app/jobs/timers.cpp, app/bus/scheduler.cpp (engine; MCP surface is P19)), #1745 (app/drivers/sessions.cpp:1585-1587 (P4)), #1846 (app/window/chrome.cpp:431-447 (part of P39)). Parity rows covered in v2 code (Aurora c6b692964, rows 1-53): 31 rows, listed in the ledger as "parity rows N".

## Notes on the sources

- Sync worker's list: rowan/v2-sync-main-1073 PORTS.md (copy: working/v2w/PORTS-sync.md); 71 rows, its method and discrepancies.
- Aurora's crosswalk: aurora/f04-v2-v1-parity c6b692964 docs/v2-v1-parity.md (rows 1-53 for v1.0.36-1.0.52; appendix for 1.0.53-1.0.73).
- Roadmap: docs/roadmap.sexp at e7a726da4 (task ids and states).
- Card reports: /Volumes/nova/ai/rowan/working/v2w/*.md; COORDINATION.md for parking and rerouting.
- Releases: the CMakeLists.txt project VERSION at each first-parent commit; "ships in" is the next version bump at or after the commit.

## Ledger: every first-parent commit in bb73e4f9..01058c7a

| commit | PR | ships in | v2 state | carried by | subject |
|---|---|---|---|---|---|
| `a17411cff` | #932 | 1.0.18 | obsolete | no port: CI model times, ROADMAP.md render, a v1 TLA+ model: no behaviour | Main red after #839: model times for nine tests, ROADMAP.md rendered, the Claude driver's unreachable failure modelled (#932) |
| `2c73b4674` | #931 | 1.0.18 | missing | t-v2-tcc-preflight | Ask macOS privacy before opening an AI's directory on another volume: no prompt (t-fa-subagent-cwd) (#931) |
| `f62da0230` | #930 | 1.0.18 | partial | P62 | nexus_sandbox run runs a probe cold in the AI's work directory (t-fa-sandbox-probe) (#930) |
| `fb90eb22c` | #934 | 1.0.18 | missing | P33 | Several live sessions of one AI, side by side; Command-N makes one (t-fa-tab-sessions step 1) (#934) |
| `b7fb66d7a` | #933 | 1.0.18 | partial | t-fa-hook-kept | nexus_sprint: prove an AI's sprint hook survives a real server restart (t-fa-hook-kept) (#933) |
| `722ca5d95` | #943 | 1.0.18 | missing | t-v2-device-flow-at-once | Sign-in from another machine: a device flow starts its CLI without a page visit (#943) |
| `f940d3f5b` | #945 | 1.0.18 | missing | t-linux-needs-sandbox-first | rpc driver: say a harness needs the macOS sandbox before asking for its login (#945) |
| `1b4c74d75` | #928 | 1.0.18 | obsolete | no port: Docs, roadmap or README only | Roadmap: t-fa-memory-others and t-fa-one-home done, with their evidence (#928) |
| `7025a40e7` | #878 | 1.0.18 | missing | P44 | touch: hide mode and the model and effort pickers as account-menu rows (#878) |
| `7c2ed42f2` | #844 | 1.0.18 | missing | P44 | android: the soft keyboard comes up, a hardware keyboard is the input, and a finger's drag scrolls (#844) |
| `7c71abc76` | #946 | 1.0.18 | obsolete | no port: v1-only internals with no v2 counterpart | Policy compiles on a thread of its own: the heap limit counts the policy's memory, not its thread's past (#946) |
| `eef3cb2b7` | #950 | 1.0.18 | obsolete | no port: Docs, roadmap or README only | roadmap: commit the page without its tables, publish them from main (#950) |
| `8899e5690` | #870 | 1.0.18 | missing | t-android-links-browser | android: links open in the device's browser (#870) |
| `cb404d132` | #846 | 1.0.18 | missing | t-v2-client-hardening | Help: on a touch screen with no keyboard the esc key in the corner is Escape (#846) |
| `47771b52d` | #953 | 1.0.18 | obsolete | no port: CI tuning | ci: models jobs cheaper per check and per job; 80 bins to 73 (#953) |
| `d55601b45` | #962 | 1.0.18 | obsolete | no port: Docs, roadmap or README only | roadmap: minimal built-in Bluesky and email tools for 1.0.x (#962) |
| `86413278d` | #956 | 1.0.18 | obsolete | no port: CI tuning | models: check the 182 install_walk traces in four TLC runs, not 182 (#956) |
| `0f847afae` | #940 | 1.0.18 | missing | P33 | Sessions in a tab: a menu of the AI's live sessions under its tab (#940) |
| `291739dae` | #964 | 1.0.18 | obsolete | no port: CI tuning | cache-warm: warm every Linux runner's android build directory by name (#964) |
| `8e2d5a181` | #965 | 1.0.18 | obsolete | no port: Release version bumps | nexus 1.0.18 (#965) |
| `a0401ed6a` | #963 | 1.0.19 | obsolete | no port: CI tuning | ci: no pull request starts TLC; every model check runs in the nightly alone (#963) |
| `93bdf54c0` | #967 | 1.0.19 | obsolete | no port: CI tuning | nightly: core-models-v2, nexus 2 core's TLA+ checks from the v2 branch (#967) |
| `cbae23290` | #970 | 1.0.19 | missing | P66 | App icon: the approved blue N and orange wave on every platform (#970) |
| `8ed002396` | #971 | 1.0.19 | obsolete | no port: Release version bumps | nexus 1.0.19 (#971) |
| `7e0edec30` | #972 | 1.0.20 | partial | P19 | Timers: nexus_bus_send's every repeats a wake on its cadence, on every harness (#972) |
| `04d96d4de` | #973 | 1.0.20 | partial | P17, P35 | /account replaces /select; the AI is told to go on after a person's switch (#973) |
| `5ff8dba62` | #941 | 1.0.20 | missing | P33 | Sessions in a tab: Command-Up/Down step through an AI's sessions (#941) |
| `a8e99ce8d` | #985 | 1.0.20 | missing | P33 | A tab shows the AI's name alone, never a session name (#985) |
| `2802a4564` | #942 | 1.0.20 | missing | P33 | Sessions in a tab: every session has a name, kept on the server (#942) |
| `04523ae9a` | #944 | 1.0.20 | missing | P33 | Sessions in a tab: Command-W asks, then archives the session (#944) |
| `ee3f81d48` | #999 | 1.0.20 | missing | t-v2-swap-after-archive | Swap: a closed session no longer ends every driver (#999) |
| `21ec30c59` | #996 | 1.0.20 | missing | P33 | Session menu on Command-Up/Down, the hotkey zoom and fade, and the Prax modifier fix (#996) |
| `7db9bfedd` | #1007 | 1.0.20 | obsolete | no port: Release version bumps | nexus 1.0.20 (#1007) |
| `b6bb31133` | #1005 | 1.0.21 | missing | P14 | Merge pull request #1005 from robotgamedevelopers/rowan/server-lines-log-only |
| `1f3144011` | #978 | 1.0.21 | obsolete | no port: Docs, roadmap or README only | Merge pull request #978 from robotgamedevelopers/rowan/ios-composers-kept |
| `6e8fd740c` | #977 | 1.0.21 | missing | t-v2-client-hardening | Merge pull request #977 from robotgamedevelopers/rowan/ios-code-block-narrow |
| `e98fbcf71` | #979 | 1.0.21 | missing | P66 | Merge pull request #979 from robotgamedevelopers/rowan/ios-server-dialog |
| `364baad12` | #975 | 1.0.21 | missing | t-v2-client-hardening | Merge pull request #975 from robotgamedevelopers/rowan/ios-modal-touch-exit |
| `ee10c6570` | #991 | 1.0.21 | missing | t-linux-setup-undo-lines | Merge pull request #991 from robotgamedevelopers/rowan/setup-undo-lines |
| `0d6240409` | #995 | 1.0.21 | missing | t-linux-setup-undo-lines | Merge pull request #995 from robotgamedevelopers/rowan/linux-first-ten-minutes |
| `1aaee598f` | #992 | 1.0.21 | obsolete | no port: Tests only | Merge pull request #992 from robotgamedevelopers/rowan/no-window-flash |
| `3bcfbc709` | #987 | 1.0.21 | partial | P45 | Merge pull request #987 from robotgamedevelopers/rowan/red-at-once |
| `27f2375c8` | #981 | 1.0.21 | obsolete | no port: Tests only | Merge pull request #981 from robotgamedevelopers/rowan/parity-agents-md |
| `b8e77d60c` | #984 | 1.0.21 | present | app/broker/mcp_server.cpp: no timeoutSeconds maximum | Merge pull request #984 from robotgamedevelopers/rowan/prefix-measure |
| `9769b67f5` | #951 | 1.0.21 | missing | P16 | Merge pull request #951 from robotgamedevelopers/rowan/linux-harness-drivers |
| `9e91ef292` | #1009 | 1.0.21 | obsolete | no port: Tests only | Merge pull request #1009 from robotgamedevelopers/rowan/display-guard-two-files |
| `39209da3f` | #968 | 1.0.21 | partial | P29 | Merge pull request #968 from robotgamedevelopers/notes-per-session |
| `0b5f1fbcc` | #980 | 1.0.21 | present | app/wall/ per-AI TMPDIR | Merge pull request #980 from robotgamedevelopers/rowan/parity-tmp |
| `cc9aba894` | #982 | 1.0.21 | present | app/wall/ push guard | Merge pull request #982 from robotgamedevelopers/rowan/parity-pushguard |
| `c19bb2924` | #990 | 1.0.21 | missing | P36 | Merge pull request #990 from robotgamedevelopers/rowan/docs-match-code |
| `099123f59` | #949 | 1.0.21 | obsolete | no port: CI tuning | Merge pull request #949 from robotgamedevelopers/rowan/cache-warm-hetzner2 |
| `2460a3f91` | #935 | 1.0.21 | missing | P13 | Merge pull request #935 from robotgamedevelopers/rowan/fa-restart-notice |
| `9888094a1` | #939 | 1.0.21 | obsolete | no port: v1-only internals with no v2 counterpart | Merge pull request #939 from robotgamedevelopers/rowan/fleet-plays-follow-nova-tools-main |
| `c968d812b` | #976 | 1.0.21 | missing | P66 | Merge pull request #976 from robotgamedevelopers/rowan/ios-account-overflow |
| `0942044a9` | #948 | 1.0.21 | missing | P16 | Merge pull request #948 from robotgamedevelopers/rowan/linux-harness-walls |
| `cf7ab19f5` | #1000 | 1.0.21 | missing | t-v2-one-client-home | Merge pull request #1000 from robotgamedevelopers/rowan/one-client-home |
| `28b59f37a` | #998 | 1.0.21 | missing | P32 | Merge pull request #998 from robotgamedevelopers/rowan/loud-policy-refusal |
| `faa9628c3` | #1010 | 1.0.21 | missing | P12 | Merge pull request #1010 from robotgamedevelopers/rowan/v1-johnny-walls |
| `417353935` | #1013 | 1.0.21 | partial | t-v2-board-attachments-confined | Merge pull request #1013 from robotgamedevelopers/rowan/v1-walls-between-ais |
| `0aa694345` | #1003 | 1.0.21 | missing | P33 | Merge pull request #1003 from robotgamedevelopers/rowan/session-clean |
| `e10fa41a4` | #1017 | 1.0.21 | missing | t-v2-walled-refusal-way-out | Merge pull request #1017 from robotgamedevelopers/rowan/v1-friend-notes-tmp |
| `ac9be4386` | #1014 | 1.0.21 | present | app/broker/mcp_server.cpp: no timeoutSeconds maximum | Merge pull request #1014 from robotgamedevelopers/rowan/own-timeout |
| `ab2dee622` | #1011 | 1.0.21 | missing | P33 | Merge pull request #1011 from robotgamedevelopers/rowan/cmdn-opening-hidden |
| `7e41ed41a` | #1019 | 1.0.21 | missing | t-v2-usage-never-waits | Merge pull request #1019 from robotgamedevelopers/rowan/v1-usage-says-why |
| `463e5c1c4` | #1020 | 1.0.21 | missing | P15 | Merge pull request #1020 from robotgamedevelopers/rowan/v1-client-ui-bugs |
| `6d328c62a` | #1022 | 1.0.21 | missing | P33 | Merge pull request #1022 from robotgamedevelopers/rowan/v1-bare-name-shows |
| `f87a9817d` | #1021 | 1.0.21 | missing | P33 | Merge pull request #1021 from robotgamedevelopers/rowan/v1-session-menu-bubble |
| `dfa0099e8` | #1024 | 1.0.21 | missing | P33 | Merge pull request #1024 from robotgamedevelopers/rowan/v1-opening-not-dirty |
| `cd1d6c680` | #1025 | 1.0.21 | present | app/drivers/wall_spec.cpp clamp_max_subagents | Merge pull request #1025 from robotgamedevelopers/rowan/v1-subagent-limit |
| `8ab012354` | #1028 | 1.0.21 | obsolete | no port: Release version bumps | nexus 1.0.21 (#1028) |
| `064f3f006` | #1027 | 1.0.22 | missing | P33 | Merge pull request #1027 from robotgamedevelopers/rowan/v1-session-menu-wrap |
| `cd9fb1bed` | #1026 | 1.0.22 | obsolete | no port: knight rider bar full width; superseded by #1118 (2/3 width, parity row 16, covered) | Merge pull request #1026 from robotgamedevelopers/rowan/v1-bar-full-width |
| `645387427` | #1023 | 1.0.22 | missing | P36 | Merge pull request #1023 from robotgamedevelopers/rowan/v1-locked-table |
| `516ec569b` | #1012 | 1.0.22 | partial | P26 | Merge pull request #1012 from robotgamedevelopers/rowan/v1-nothing-lost |
| `cde411e7a` | #1030 | 1.0.22 | missing | P34 | Merge pull request #1030 from robotgamedevelopers/rowan/v1-archive-select-cue |
| `b3fe54121` | #1031 | 1.0.22 | missing | P34 | Merge pull request #1031 from robotgamedevelopers/rowan/v1-archive-name |
| `33405b2c3` | #1015 | 1.0.22 | partial | t-v2-ended-work | Merge pull request #1015 from robotgamedevelopers/rowan/v1-honest-return |
| `d4b808a53` | #986 | 1.0.22 | missing | P34 | Merge pull request #986 from robotgamedevelopers/rowan/session-load |
| `8b56758dc` | #1032 | 1.0.22 | missing | P36 | Merge pull request #1032 from robotgamedevelopers/rowan/v1-person-bubble-as-prompt |
| `922ffe959` | #1035 | 1.0.22 | missing | P35 | Merge pull request #1035 from robotgamedevelopers/rowan/v1-per-session-commands |
| `e1083659f` | #1034 | 1.0.22 | partial | P31 | Merge pull request #1034 from robotgamedevelopers/rowan/v1-nexus-ui-tool |
| `4594785b7` | #1033 | 1.0.22 | partial | P17 | Merge pull request #1033 from robotgamedevelopers/rowan/v1-agents-command |
| `cee3f7331` | #1036 | 1.0.22 | obsolete | no port: Release version bumps | nexus 1.0.22 (#1036) |
| `4beb8712d` | #1037 | 1.0.23 | missing | P11 | Merge pull request #1037 from robotgamedevelopers/rowan/v1-grok-out-of-credits |
| `97abf7659` | #1029 | 1.0.23 | missing | P33, P46 | Merge pull request #1029 from robotgamedevelopers/rowan/v1-bar-per-session |
| `d3400ba81` | #1039 | 1.0.23 | missing | P36 | Merge pull request #1039 from robotgamedevelopers/rowan/v1-paste-as-quote |
| `76328bf4f` | #1040 | 1.0.23 | missing | P34 | Merge pull request #1040 from robotgamedevelopers/rowan/v1-slash-load |
| `db8591914` | #1038 | 1.0.23 | obsolete | no port: Release version bumps | nexus 1.0.23 (#1038) |
| `73447ffba` | #1042 | 1.0.24 | missing | t-v2-deploy-window-first | Merge pull request #1042 from robotgamedevelopers/rowan/v1-deploy-window-first |
| `6fe38bb33` | #1041 | 1.0.24 | missing | P32 | Merge pull request #1041 from robotgamedevelopers/rowan/v1-policy-refusal-silent |
| `7183679d6` | #1043 | 1.0.24 | partial | P54 | Merge pull request #1043 from robotgamedevelopers/rowan/v1-housekeep-one-run |
| `b3ed8956a` | #1044 | 1.0.24 | obsolete | no port: Tests only | Merge pull request #1044 from robotgamedevelopers/rowan/v1-android-shards |
| `49f66cf74` | #1047 | 1.0.24 | missing | P33 | Merge pull request #1047 from robotgamedevelopers/rowan/v1-no-switch-flash |
| `476f736f4` | #1049 | 1.0.24 | missing | P33 | Merge pull request #1049 from robotgamedevelopers/rowan/v1-menu-cmd-enter-esc |
| `280c38405` | #1048 | 1.0.24 | missing | P36 | Merge pull request #1048 from robotgamedevelopers/rowan/v1-paste-link-plain |
| `bfdf8ef6c` | #1046 | 1.0.24 | missing | P35 | Merge pull request #1046 from robotgamedevelopers/rowan/v1-no-help-hotkey |
| `e28660c7a` | #1045 | 1.0.24 | missing | P34 | Merge pull request #1045 from robotgamedevelopers/rowan/v1-load-dialog-clean |
| `cb17ce5ca` | #1050 | 1.0.24 | obsolete | no port: Release version bumps | nexus 1.0.24 (#1050) |
| `f6db6d072` | #1052 | 1.0.25 | missing | P34 | Load's selector header reads "Load Session" (#1052) |
| `0ed6be83f` | #1053 | 1.0.25 | obsolete | no port: Tests only | Offscreen renders draw the window configured theme (#1053) |
| `78787ecbd` | #1057 | 1.0.25 | obsolete | no port: Tests only | Merge pull request #1057 from robotgamedevelopers/stella/isolate-housekeeping-posix |
| `bd98d2ebf` | #1056 | 1.0.25 | missing | P35 | Merge pull request #1056 from robotgamedevelopers/stella/prompt-command-history-1025 |
| `bc872fa45` | #1055 | 1.0.25 | missing | P36 | Merge pull request #1055 from robotgamedevelopers/rowan/v1-compacting-above-bar |
| `0b0c5a5ad` | #1058 | 1.0.25 | missing | P15 | Merge pull request #1058 from robotgamedevelopers/stella/picker-enrollment |
| `547b4df62` | #1054 | 1.0.25 | obsolete | no port: Release version bumps | Merge pull request #1054 from robotgamedevelopers/stella/release-1.0.25 |
| `8ceb77234` | #1059 | 1.0.26 | obsolete | no port: Docs, roadmap or README only | Merge pull request #1059 from robotgamedevelopers/stella/nexus-docs-review |
| `4a8f566c4` | #1060 | 1.0.26 | missing | P35 | Merge pull request #1060 from robotgamedevelopers/stella/account-only |
| `d79f5ccbe` | #1061 | 1.0.26 | present | app/drivers/harness_update.{h,cpp} | Merge pull request #1061 from robotgamedevelopers/stella/harness-update-command |
| `f13c05649` | #1062 | 1.0.26 | present | app/drivers/harness_update.{h,cpp} | Merge pull request #1062 from robotgamedevelopers/stella/global-harness-refresh |
| `e347466c2` | #1063 | 1.0.26 | missing | P35 | Merge pull request #1063 from robotgamedevelopers/stella/cmd-enter-wake |
| `62111adf9` | #1065 | 1.0.27 | partial | t-v2-agy-g1-credits, t-v2-version-and-hello | Merge pull request #1065 from robotgamedevelopers/emma/v1.0.27-version-and-server |
| `60e22cd66` | #1064 | 1.0.28 | missing | t-v2-client-hardening | Merge pull request #1064 from robotgamedevelopers/emma/v1.0.29-client-and-hygiene |
| `d9ae6e35b` | #1066 | 1.0.29 | partial | t-v2-ended-work | Merge pull request #1066 from robotgamedevelopers/emma/v1.0.30-clone-and-return-brief |
| `24d8cac1c` | #1067 | 1.0.30 | partial | t-v2-wall-broker-hardening | Merge pull request #1067 from robotgamedevelopers/emma/v1.0.28-walls-and-brokers |
| `ae2dee4e1` | #1068 | 1.0.31 | missing | roadmap (by number) | Merge pull request #1068 from robotgamedevelopers/emma/v1.0.32-bsky-tool |
| `b5b6d0dbd` | #1069 | 1.0.32 | missing | roadmap (by number) | Merge pull request #1069 from robotgamedevelopers/emma/v1.0.34-mail-tool |
| `b9500f40d` | #1070 | 1.0.33 | partial | P60 | Merge pull request #1070 from robotgamedevelopers/emma/v1.0.33-discord-tool |
| `02c20541d` | #1071 | 1.0.34 | partial | t-v2-agy-g1-credits, t-v2-availability-and-health | Merge pull request #1071 from robotgamedevelopers/emma/v1.0.31-friend-alerts-and-health |
| `ac4191e39` | #1072 | 1.0.35 | partial | t-v2-agy-g1-credits, t-v2-availability-and-health, t-v2-ended-work | Merge pull request #1072 from robotgamedevelopers/emma/v1.0.35-availability-and-agy-credits |
| `236eb9af7` | #1106 | 1.0.36 | partial | parity rows 1,2,3,4,5 (covered 1,2,3,4); t-v2-macos-tcc-reset | Merge pull request #1106 from robotgamedevelopers/emma/v1.0.36-release |
| `d74ee060c` | #1107 | 1.0.37 | present | parity rows 6 | Merge pull request #1107 from robotgamedevelopers/emma/v1-cursor-waiting |
| `0c00e1d1b` | #1114 | 1.0.37 | partial | parity rows 7,8,9,11,12,13,10 (covered 7,8,9,11,12,13) | Merge pull request #1114 from robotgamedevelopers/emma/v1-ux-and-lag |
| `9a9f409a0` | #1116 | 1.0.38 | present | parity rows 14,15 | Merge pull request #1116 from robotgamedevelopers/emma/v1.0.38-credits-recovery |
| `307c9cd0f` | #1118 | 1.0.39 | present | parity rows 16,17,18 | Merge pull request #1118 from robotgamedevelopers/emma/v1.0.39-scanner-two-thirds |
| `6031871f3` | #1119 | 1.0.40 | partial | parity rows 19,20,21 (covered 19,20) | Merge pull request #1119 from robotgamedevelopers/emma/v1.0.40-menu-and-silent-turns |
| `d846f15cc` | #1121 | 1.0.41 | present | parity rows 22 | Merge pull request #1121 from robotgamedevelopers/emma/v1.0.41-antigravity-ai-credits |
| `297041ab7` | #1122 | 1.0.42 | present | parity rows 23,24 | Merge pull request #1122 from robotgamedevelopers/emma/v1.0.42-hide-step-and-muse-spark |
| `1709b11f6` | #1123 | 1.0.43 | present | parity rows 26,27,28 | Merge pull request #1123 from robotgamedevelopers/emma/v1.0.43-blue-retry-cmdh-and-muse-slots |
| `82daf295d` | #1126 | 1.0.44 | present | parity rows 29,30,31,32,33,34 | Merge pull request #1126 from robotgamedevelopers/emma/v1.0.44-max-subagents-1024 |
| `106222c18` |  | 1.0.45 | obsolete | no port: Docs, roadmap or README only | Plan the post-v2 fleet resource model before the Sprint v3 port |
| `b6767fc5d` |  | 1.0.45 | obsolete | no port: Docs, roadmap or README only | Plan fleet discovery by tags and available capacity |
| `bcd0d57f7` |  | 1.0.45 | obsolete | no port: Docs, roadmap or README only | Assign the resource system to Nexus fleet management |
| `b40bd3210` |  | 1.0.45 | obsolete | no port: Docs, roadmap or README only | Require standalone fleet access before Sprint integration |
| `16566f689` |  | 1.0.45 | obsolete | no port: Docs, roadmap or README only | Plan the AI and fleet dashboard between sprints |
| `c02e89b90` | #1129 | 1.0.45 | missing | parity rows 35,36,37; t-v2-fleet-vault-job | Merge pull request #1129 from robotgamedevelopers/stella/point-fleet-vault |
| `8606e51d1` | #1130 | 1.0.46 | missing | parity rows 38; t-v2-provider-notices | Merge pull request #1130 from robotgamedevelopers/stella/v1-account-credit-notice |
| `6304df939` | #1131 | 1.0.47 | missing | parity rows 39,40,41,42,43,44; t-v2-turn-boundary-order | Merge pull request #1131 from robotgamedevelopers/stella/v1-turn-order |
| `9a65ada58` | #1132 | 1.0.48 | missing | parity rows 45; t-v2-api-key-trim | Merge pull request #1132 from robotgamedevelopers/stella/v1-api-key-paste |
| `5daf21d34` | #1133 | 1.0.50 | missing | parity rows 46,47,48; t-v2-provider-notices, t-v2-fd-budget | Merge pull request #1133 from robotgamedevelopers/stella/v1-codex-network-error |
| `6da272050` | #1134 | 1.0.50 | missing | parity rows 49,50,51; P27 | Merge pull request #1134 from robotgamedevelopers/stella/v1-tab-bus |
| `311cef9a0` | #1135 | 1.0.51 | missing | parity rows 52; t-v2-codex-account-budget | Merge pull request #1135 from robotgamedevelopers/stella/v1-account-capacity |
| `5d4ac1224` | #1136 | 1.0.52 | missing | parity rows 53; t-v2-retire-session-open | Merge pull request #1136 from robotgamedevelopers/manual-context-tabs-20261207 |
| `e70c10757` | #1140 | 1.0.53 | missing | t-v2-fable-catalog | Merge pull request #1140 from robotgamedevelopers/rowan/v1-fable-catalog |
| `fe0ab8557` | #1139 | 1.0.53 | partial | t-v2-usage-card-locked | Merge pull request #1139 from robotgamedevelopers/rowan/v1-usage-format |
| `ffe513fb0` | #1138 | 1.0.53 | partial | t-v2-overdue-timers-one-turn | Merge pull request #1138 from robotgamedevelopers/rowan/v1-overdue-timers-one-turn |
| `970c2712b` | #1141 | 1.0.53 | missing | t-v2-who-children | Merge pull request #1141 from robotgamedevelopers/rowan/v1-who-collapse-programs |
| `e7e1158fe` | #1142 | 1.0.53 | missing | t-v2-friend-notes-collapse | Merge pull request #1142 from robotgamedevelopers/rowan/v1-friend-notes-collapse-restarts |
| `1c0cab99b` | #1143 | 1.0.53 | obsolete | no port: Release version bumps | Merge pull request #1143 from robotgamedevelopers/rowan/release-1.0.53 |
| `238713ea0` | #1146 | 1.0.54 | missing | t-v2-held-blank-line | Merge pull request #1146 from robotgamedevelopers/rowan/v1-held-paragraphs |
| `dc2f7eac6` | #1147 | 1.0.54 | obsolete | no port: Release version bumps | Merge pull request #1147 from robotgamedevelopers/rowan/release-1.0.54 |
| `06f37a7f5` | #1144 | 1.0.55 | obsolete | no port: Docs, roadmap or README only | Merge pull request #1144 from robotgamedevelopers/rowan/docs-admin-or-sandbox |
| `3fbcaae99` | #1149 | 1.0.55 | missing | roadmap (by number) | Merge pull request #1149 from robotgamedevelopers/rowan/v1-installing-ai-admin |
| `1ec169704` | #1150 | 1.0.55 | missing | roadmap (by number) | Merge pull request #1150 from robotgamedevelopers/rowan/v1-primary-admin-everywhere |
| `37e3af52a` | #1155 | 1.0.55 | obsolete | no port: CI tuning | Merge pull request #1155 from robotgamedevelopers/rowan/v1-ci-warm |
| `7daecd7d3` | #1154 | 1.0.55 | missing | t-v2-turn-boundary-order | Merge pull request #1154 from robotgamedevelopers/rowan/v1-no-delivery-notice |
| `df0805e3d` | #1156 | 1.0.55 | missing | t-v2-usage-never-waits | Merge pull request #1156 from robotgamedevelopers/rowan/v1-usage-no-wait |
| `151a19a55` | #1153 | 1.0.55 | partial | t-v2-usage-card-locked | Merge pull request #1153 from robotgamedevelopers/rowan/v1-usage-claude-windows-only |
| `757070755` | #1158 | 1.0.55 | missing | t-v2-claude-oauth-check | Merge pull request #1158 from robotgamedevelopers/rowan/claude-oauth-read |
| `9337eb8e9` | #1159 | 1.0.55 | missing | t-v2-server-audit-fixes | Merge pull request #1159 from robotgamedevelopers/rowan/cairn-lock-race |
| `438068439` | #1160 | 1.0.55 | partial | t-v2-house-receipt | Merge pull request #1160 from robotgamedevelopers/rowan/house-message-delivery |
| `da3afc1c2` | #1161 | 1.0.55 | missing | t-v2-install-audit-fixes | Merge pull request #1161 from robotgamedevelopers/rowan/install-canary-target-helper |
| `b92b02f1e` | #1162 | 1.0.55 | obsolete | no port: Docs, roadmap or README only | Merge pull request #1162 from robotgamedevelopers/rowan/roadmap-before-login |
| `b5a18040d` | #1163 | 1.0.55 | obsolete | no port: Docs, roadmap or README only | Merge pull request #1163 from robotgamedevelopers/rowan/roadmap-before-login-platforms |
| `9b6cf933c` | #1164 | 1.0.55 | missing | t-v2-fable-catalog | Merge pull request #1164 from robotgamedevelopers/rowan/re-claude-picker |
| `7b066a430` | #1165 | 1.0.55 | missing | t-v2-kept-host-tool-calls | Merge pull request #1165 from robotgamedevelopers/rowan/re-grok-children |
| `a438ac26c` | #1166 | 1.0.55 | missing | t-v2-kept-host-tool-calls | Merge pull request #1166 from robotgamedevelopers/rowan/re-tool-cancel |
| `af509fb77` | #1167 | 1.0.55 | missing | t-v2-project-tools | Merge pull request #1167 from robotgamedevelopers/rowan/re-shell-files |
| `f26fbcd6b` | #1169 | 1.0.55 | missing | t-v2-sentence-cut | Merge pull request #1169 from robotgamedevelopers/rowan/re-bus-summaries |
| `118491266` | #1170 | 1.0.55 | partial | t-v2-no-self-delivery | Merge pull request #1170 from robotgamedevelopers/rowan/re-bus-self-send |
| `78cbc859f` | #1171 | 1.0.55 | missing | t-v2-bus-status-both | Merge pull request #1171 from robotgamedevelopers/rowan/re-bus-status-both |
| `6d27549a1` | #1176 | 1.0.55 | missing | t-v2-who-children | Merge pull request #1176 from robotgamedevelopers/rowan/re-children-who-session |
| `ef42df2a8` | #1172 | 1.0.55 | missing | t-v2-return-brief | Merge pull request #1172 from robotgamedevelopers/rowan/re-return-brief |
| `2173ce95d` | #1174 | 1.0.55 | missing | t-v2-child-counts | Merge pull request #1174 from robotgamedevelopers/rowan/re-children-wake-once |
| `f6917f49a` | #1175 | 1.0.55 | missing | t-v2-child-counts | Merge pull request #1175 from robotgamedevelopers/rowan/re-children-disowned |
| `2463a1ec3` | #1177 | 1.0.55 | partial | t-v2-usage-card-locked | Merge pull request #1177 from robotgamedevelopers/rowan/usage-only-percent |
| `17f39389c` | #1168 | 1.0.55 | partial | t-v2-own-release-ended-work | Merge pull request #1168 from robotgamedevelopers/rowan/re-ended-work-release |
| `f41fa67cf` | #1179 | 1.0.55 | obsolete | no port: Release version bumps | Merge pull request #1179 from robotgamedevelopers/rowan/v1.0.55 |
| `1495fa602` | #1173 | 1.0.56 | missing | t-v2-child-counts | Merge pull request #1173 from robotgamedevelopers/rowan/re-agy-stalled-child |
| `cab639c98` | #1178 | 1.0.56 | missing | t-v2-antigravity-edges | Merge pull request #1178 from robotgamedevelopers/rowan/re-credits-antigravity |
| `eb9c02164` | #1181 | 1.0.56 | missing | t-v2-project-tools | Merge pull request #1181 from robotgamedevelopers/rowan/project-tool-error-cause |
| `21d3ad7e8` | #1183 | 1.0.56 | missing | t-v2-claude-resume-notfound | Merge pull request #1183 from robotgamedevelopers/rowan/claude-resume-notfound-first-prompt |
| `bfe946023` | #1184 | 1.0.56 | missing | t-v2-child-counts | Merge pull request #1184 from robotgamedevelopers/rowan/claude-child-agents-compare-cap |
| `538948dc1` | #1180 | 1.0.56 | missing | t-v2-kept-host-tool-calls | Merge pull request #1180 from robotgamedevelopers/rowan/rpc-stop-crossing-turn-end |
| `9fa803fd2` | #1182 | 1.0.56 | missing | t-v2-project-tools | Merge pull request #1182 from robotgamedevelopers/rowan/project-room-unlinked-cleanup |
| `57b6fff2d` | #1185 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1185 from robotgamedevelopers/rowan/house-trim-to-empty-writes-header |
| `176107c68` | #1187 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1187 from robotgamedevelopers/rowan/mail-call-read-whole-request |
| `4d3f99d4e` | #1188 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1188 from robotgamedevelopers/rowan/terminal-drain-before-exit-line |
| `e81419e28` | #1189 | 1.0.56 | missing | t-v2-git-grant-close | Merge pull request #1189 from robotgamedevelopers/rowan/git-grant-bounded-close |
| `7f9cba4e4` | #1186 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1186 from robotgamedevelopers/rowan/house-readwhole-error |
| `7ae498033` | #1190 | 1.0.56 | missing | t-v2-offduty-goal-order | Merge pull request #1190 from robotgamedevelopers/rowan/offduty-goal-index |
| `f9f93c56c` | #1191 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1191 from robotgamedevelopers/rowan/credits-book-save-failure-logged |
| `e991a31f8` | #1192 | 1.0.56 | missing | t-v2-server-audit-fixes | Merge pull request #1192 from robotgamedevelopers/rowan/held-signal-after-reap |
| `60c51db63` | #1193 | 1.0.56 | missing | t-v2-window-audit-fixes | Merge pull request #1193 from robotgamedevelopers/rowan/attention-after-server-restart |
| `55fad03a8` | #1199 | 1.0.56 | missing | t-v2-install-audit-fixes | Merge pull request #1199 from robotgamedevelopers/rowan/supervise-start-clears-state |
| `620dabd7b` | #1195 | 1.0.56 | missing | t-v2-window-audit-fixes | Merge pull request #1195 from robotgamedevelopers/rowan/markdown-table-image-crash |
| `c9b59ec11` | #1196 | 1.0.56 | missing | t-v2-window-audit-fixes | Merge pull request #1196 from robotgamedevelopers/rowan/blip-count-on-failed-send |
| `01e16724e` | #1200 | 1.0.56 | missing | t-v2-install-audit-fixes | Merge pull request #1200 from robotgamedevelopers/rowan/handover-resumed-rollback-exit |
| `800a39d3e` | #1201 | 1.0.56 | missing | t-v2-install-audit-fixes | Merge pull request #1201 from robotgamedevelopers/rowan/setup-confirm-draining |
| `becff6db1` | #1197 | 1.0.56 | missing | t-v2-window-audit-fixes | Merge pull request #1197 from robotgamedevelopers/rowan/attachment-wake-after-close |
| `392341f8d` | #1198 | 1.0.56 | missing | t-v2-window-audit-fixes | Merge pull request #1198 from robotgamedevelopers/rowan/restart-save-fail-reclaims-drafts |
| `40650c216` | #1194 | 1.0.56 | obsolete | no port: Tests only | Merge pull request #1194 from robotgamedevelopers/rowan/drivers-swap-version-test |
| `eff4d6351` | #1202 | 1.0.56 | missing | t-v2-install-audit-fixes | Merge pull request #1202 from robotgamedevelopers/rowan/setup-writefile-fd-leak |
| `babc33844` | #1203 | 1.0.56 | obsolete | no port: Release version bumps | Merge pull request #1203 from robotgamedevelopers/rowan/v1.0.56 |
| `70968af3a` | #1204 | 1.0.57 | missing | t-v2-reload-after-closed-load | Merge pull request #1204 from robotgamedevelopers/rowan/tab-sessions-never-shows-closed |
| `263f86376` | #1205 | 1.0.57 | obsolete | no port: Release version bumps | Merge pull request #1205 from robotgamedevelopers/rowan/v1.0.57 |
| `b1abb783a` | #1206 | 1.0.58 | partial | P47 | Merge pull request #1206 from robotgamedevelopers/rowan/v1-latex-arrows |
| `327a5cc02` | #1207 | 1.0.58 | missing | t-v2-new-terminal-close | Merge pull request #1207 from robotgamedevelopers/rowan/v1-new-terminal-commands |
| `878fcf069` | #1208 | 1.0.58 | obsolete | no port: Release version bumps | Merge pull request #1208 from robotgamedevelopers/rowan/v1.0.58 |
| `55c9a53f4` | #1209 | 1.0.59 | partial | P48, P55, t-v2-merge-close-all-stop | Merge pull request #1209 from robotgamedevelopers/rowan/merge-tabs |
| `9c0fbfb20` | #1210 | 1.0.59 | obsolete | no port: Release version bumps | Merge pull request #1210 from robotgamedevelopers/rowan/v1.0.59 |
| `9001cd38e` | #1211 | 1.0.60 | missing | t-v2-muse-fixes | Merge pull request #1211 from robotgamedevelopers/rowan/muse-model-target |
| `76858bec3` | #1213 | 1.0.60 | partial | P27, t-v2-session-model-effort | Merge pull request #1213 from robotgamedevelopers/rowan/session-model-effort |
| `2d26d98f2` | #1214 | 1.0.60 | missing | t-v2-slash-any-send-key | Merge pull request #1214 from robotgamedevelopers/rowan/slash-send-keys |
| `9fdf13af2` | #1212 | 1.0.60 | obsolete | no port: Release version bumps | Merge pull request #1212 from robotgamedevelopers/rowan/v1.0.60 |
| `42ce7ae19` | #1219 | 1.0.61 | partial | t-v2-stop-blank-slate, t-v2-stop-all-last-tab, t-v2-grey-pip, t-v2-fresh-drops-declarations | Merge pull request #1219 from robotgamedevelopers/rowan/v1-stop-means-grey |
| `1b86428fd` |  | 1.0.61 | obsolete | no port: Docs, roadmap or README only | Update README.md |
| `eb8341f6e` |  | 1.0.61 | obsolete | no port: Docs, roadmap or README only | Update README.md |
| `904954a23` |  | 1.0.61 | obsolete | no port: Docs, roadmap or README only | Update README.md |
| `6a3a94c07` |  | 1.0.61 | obsolete | no port: Docs, roadmap or README only | Update README.md |
| `a00cd26f7` | #1221 | 1.0.61 | obsolete | no port: Release version bumps | Merge pull request #1221 from robotgamedevelopers/rowan/v1.0.61 |
| `93fb94b9e` | #1215 | 1.0.62 | missing | t-v2-antigravity-verify | Merge pull request #1215 from robotgamedevelopers/rowan/antigravity-verify-link |
| `9ae004705` | #1217 | 1.0.62 | missing | P18, t-v2-muse-fixes | Merge pull request #1217 from robotgamedevelopers/wonder-medium |
| `a2167fc3e` | #1216 | 1.0.62 | missing | t-v2-large-pasted-images | Merge pull request #1216 from robotgamedevelopers/rowan/big-pasted-images |
| `ba02c38e9` | #1222 | 1.0.62 | missing | t-v2-tab-wrap | Merge pull request #1222 from robotgamedevelopers/rowan/v1-tab-menu-wrap |
| `2030348e6` | #1223 | 1.0.62 | partial | t-v2-stop-blank-slate, t-v2-stop-all-last-tab | Merge pull request #1223 from robotgamedevelopers/rowan/v1-blank-slate |
| `0e5d52b94` | #1224 | 1.0.62 | obsolete | no port: Release version bumps | Merge pull request #1224 from robotgamedevelopers/rowan/v1.0.62 |
| `5a87ba368` | #1051 | 1.0.63 | missing | t-v2-terminal-undo-close | terminals: undo close (Command-W keeps the shell, Command-Shift-T reopens it) (#1051) |
| `a959ed95e` | #1225 | 1.0.63 | missing | t-v2-one-selection-dialog | v1: one selection dialog, no toolkit dialogs (#1225) |
| `7aa0061e6` | #1242 | 1.0.63 | partial | t-v2-merge-keeps-archived | merge: archiving the summary pass's session revives nothing (#1242) |
| `e3f3bd4ff` | #1257 | 1.0.63 | obsolete | no port: Release version bumps | Merge pull request #1257 from robotgamedevelopers/rowan/v1.0.63 |
| `7cf7bbe7e` | #1272 | 1.0.64 | partial | t-v2-stay-stopped, t-v2-grey-pip | Merge pull request #1272 from robotgamedevelopers/rowan/v1-stay-stopped |
| `74e09c8b2` | #1293 | 1.0.64 | partial | t-v2-merge-close-all-stop | /merge and /close all stop busy sources first, never wait on them (#1293) |
| `2d733ad96` | #1299 | 1.0.64 | obsolete | no port: Release version bumps | Merge pull request #1299 from robotgamedevelopers/rowan/v1.0.64 |
| `7afcc7e18` | #1302 | 1.0.65 | partial | t-v2-merge-close-all-stop | merge: what /merge's stop stopped and dropped survives a restart (#1302) |
| `61d8c6a0c` | #1295 | 1.0.65 | partial | t-v2-stop-blank-slate, t-v2-stop-all-last-tab, t-v2-stay-stopped | Merge pull request #1295 from robotgamedevelopers/rowan/v1-stop-clears-queue |
| `5054d4d05` | #1298 | 1.0.65 | present | app/window/transcript.cpp quote_image_into_draft, copy_image_at_original_resolution | Merge pull request #1298 from robotgamedevelopers/rowan/v1-image-quote-copy |
| `14ed941d6` | #1301 | 1.0.65 | partial | P50 | Merge pull request #1301 from robotgamedevelopers/rowan/v1-stop-clears-harness |
| `d869ad6ea` | #1310 | 1.0.65 | obsolete | no port: Release version bumps | Merge pull request #1310 from robotgamedevelopers/rowan/v1.0.65 |
| `50d84d22d` | #1313 | 1.0.66 | missing | P10 | Merge pull request #1313 from robotgamedevelopers/rowan/v1-child-labels |
| `95cf7d0ab` | #1316 | 1.0.66 | missing | P24 | Merge pull request #1316 from robotgamedevelopers/rowan/v1-overdue-notes |
| `3f9fc65ed` | #1315 | 1.0.66 | obsolete | no port: Docs, roadmap or README only | Merge pull request #1315 from robotgamedevelopers/rowan/v1-pip-truth |
| `75162066e` | #1319 | 1.0.66 | obsolete | no port: Release version bumps | Merge pull request #1319 from robotgamedevelopers/rowan/v1.0.66 |
| `2ba6b763d` | #1322 | 1.0.67 | missing | P38 | Merge pull request #1322 from robotgamedevelopers/rowan/v1-session-dot-colour |
| `1fbfa4b4c` | #1324 | 1.0.67 | obsolete | no port: Release version bumps | Merge pull request #1324 from robotgamedevelopers/rowan/v1.0.67 |
| `0b8574508` | #1330 | 1.0.68 | present | app/edges/commit_identity.{h,cpp} | config: commit guard reads raw commit objects, not git log's re-encoding (#1330) |
| `c8a8e6648` | #1328 | 1.0.68 | obsolete | no port: CI tuning | ci: ci-everywhere: red only on a check that finished red; any other leaves it not verified (#1328) |
| `60769e080` | #1329 | 1.0.68 | obsolete | no port: CI tuning | ci: restart the Windows build directory whose cached MSVC toolset is gone (#1329) |
| `bfcc213fd` | #1335 | 1.0.68 | obsolete | no port: CI tuning | ci: -everywhere: a leg whose step finished red before a cancel or timeout is failed (#1335) |
| `10e99902b` | #1339 | 1.0.68 | obsolete | no port: Docs, roadmap or README only | roadmap: v1.0.x, the automatic model switch as a light blue bubble (#1339) |
| `eabf68e81` | #1340 | 1.0.68 | partial | P23 | roadmap: v1.0.x, the stopped state in who and the friend notes (#1340) |
| `264b01713` | #1338 | 1.0.68 | missing | P57 | git-connect reaches a second git host (git-mas), so an AI home can leave GitHub (#1338) |
| `bf6c453c2` | #1341 | 1.0.68 | obsolete | no port: Release version bumps | nexus 1.0.68 (#1341) |
| `7d65028f3` | #1342 | 1.0.69 | partial | P23 | roadmap: the person's stop is simply stopped; the old kind splits into turn-ended, session-broke and off-duty (#1342) |
| `3573049b4` | #1343 | 1.0.69 | obsolete | no port: Docs, roadmap or README only | roadmap: v1.0.x out of credits is red, the prompt and the session menu's circle (Glenn, 2026-12-10) (#1343) |
| `23925d624` |  | 1.0.69 | partial | P23 | friend notes: stopped is the person's stop; turn-ended, session-broke, off-duty; the human kind removed (WIP) |
| `fa11243ac` |  | 1.0.69 | partial | P23 | FriendPush.tla: the person's stop and a broken session, never told as a turn ending; witnesses and the walk's stop (WIP) |
| `72367005c` |  | 1.0.69 | partial | P23 | StopGrey.tla: who reads a stopped AI as stopped, and its start and end are told; witness whoIdle (WIP) |
| `4415e1e6f` |  | 1.0.69 | partial | P23 | docs, tools.json, AGENTS.md and the roadmap: the stopped state, the split kinds, the human note removed (WIP) |
| `36629dbc1` |  | 1.0.69 | partial | P23 | notify: the old stopped setting carried once, tested; tools.json kept inside the prefix budget |
| `6e32fe0a3` |  | 1.0.69 | missing | P57 | git routes: an AI's extra git routes beside its home, listed per host (t-git-extra-routes) |
| `331e3daf4` |  | 1.0.69 | obsolete | no port: Release version bumps | nexus 1.0.69 |
| `c5bb693fa` |  | 1.0.70 | obsolete | no port: Docs, roadmap or README only | Merge GitHub main (Glenn's README update) into main after the git-robot round trip |
| `589dfe945` | #1445 | 1.0.70 | missing | P58 | fleet: pin the packaged plays to nova-tools v2.0.123 (#1445) |
| `62b4a1900` | #1701 | 1.0.70 | missing | P30 | The UI comes from the server: every linked window runs the server's client bundle (#1701) |
| `a26d9d131` | #1702 | 1.0.70 | obsolete | no port: Release version bumps | release: 1.0.70 (#1702) |
| `5d1bb768c` | #1703 | 1.0.71 | missing | P30 | ui bundle: a hidden window takes the server's bundle (on the link's thread) (#1703) |
| `db87c4c81` | #1704 | 1.0.71 | obsolete | no port: Release version bumps | release: 1.0.71 (#1704) |
| `fd3b9d18a` | #1905 | 1.0.72 | obsolete | no port: CI tuning | cache-warm: drop captain-1..3 (WSL, nova with sudo) from the Linux matrix (#1905) |
| `1b3f8284c` | #1750 | 1.0.72 | missing | P43 | Run Nexus commands independently of staged files and uploads (#1750) |
| `924d16db9` | #1745 | 1.0.72 | partial | P4 | Keep terminal provider throttles out of automatic recovery (#1745) |
| `7a0e67300` | #1778 | 1.0.72 | missing | P70 | Require macOS library validation for team-signed renderer updates (#1778) |
| `0edfb98c5` | #1841 | 1.0.72 | missing | P3, P53, P59 | Protect config history and fleet staging, check Claude folders and order sweep events (#1841) |
| `45f2b8108` | #1846 | 1.0.72 | partial | P39 | Use the live phone and tablet policy for conversation widths (#1846) |
| `fcd511b84` | #1855 | 1.0.72 | missing | P64 | Keep mobile link failures to a short caption for the step that failed (#1855) |
| `f6615917e` | #1894 | 1.0.72 | missing | P42 | Configure CSS, script and panel fitting per dashboard (#1894) |
| `97ff7bd25` | #1909 | 1.0.72 | missing | P41 | Send mouse reports to server terminal programs that request them (#1909) |
| `e91b17750` | #1911 | 1.0.72 | missing | P40 | Keep narrow header tabs beside the clock and reveal the selected tab after resizing (#1911) |
| `4b7ce7a85` | #1979 | 1.0.72 | missing | P51 | Keep driver stderr out of retirement notices after a server swap (#1979) |
| `222cbb031` | #2001 | 1.0.72 | obsolete | no port: v1-only internals with no v2 counterpart | formats: kSchemaBuild follows #1894's Dashboard.id, which reads through; main builds again (#2001) |
| `c51d389de` | #1919 | 1.0.72 | missing | P25 | A timed-out health check never turns an AI's tabs red; who <name> says each tab's pip and why (#1919) |
| `55eb58f81` | #2007 | 1.0.72 | obsolete | no port: CI tuning | ci: a newer push to a pull request frees its concurrency group at once (#2007) |
| `ad57ea6b7` | #1711 | 1.0.72 | obsolete | no port: Docs, roadmap or README only | Record the offline Claude Code 2.1.346 version check (#1711) |
| `bd58dedee` | #1710 | 1.0.72 | missing | A1710 | Require the inline swap witness to delay both replies and record SWAP-9 evidence (#1710) |
| `c8b79cd62` | #1713 | 1.0.72 | missing | A1713 | Exercise the native dialog contract across all harnesses (#1713) |
| `1931e969c` | #1719 | 1.0.72 | missing | P8 | Check each staged Muse grant once per sign-in attempt (#1719) |
| `6cff70322` | #1731 | 1.0.72 | missing | A1731 | Exercise the server's swap request before and after the worker reads the build (#1731) |
| `91ebbe0de` | #1733 | 1.0.72 | missing | P6 | Align model catalog refresh triggers across all five harnesses (#1733) |
| `612bdefac` | #1708 | 1.0.72 | missing | P5 | Surface toolbox failures while harness calls are still pending (#1708) |
| `6fce5a641` | #1747 | 1.0.72 | missing | P7 | Verify Muse image delivery on prompts, steers and MCP results (#1747) |
| `30a4f4281` | #1764 | 1.0.72 | missing | P52 | Defer automatic config pushes during macOS background startup (#1764) |
| `783bb196b` | #1767 | 1.0.72 | missing | P64 | Require an exact saved host pin across SSH key types (#1767) |
| `6649240fd` | #1777 | 1.0.72 | missing | P64 | Sync mobile link files and publish complete replacements (EDGE-18) (#1777) |
| `46397c913` | #1780 | 1.0.72 | missing | A1780 | Read driver wake prompt text from one packaged JSON file (#1780) |
| `21fbf81f8` | #1783 | 1.0.72 | missing | A1783 | Read all three Nova tool deadlines from one shared timeout policy (#1783) |
| `c6cc5d6ee` | #1786 | 1.0.72 | missing | P15 | Wait for the login window before timing out an unclaimed sign-in (#1786) |
| `e16de77a6` | #1797 | 1.0.72 | missing | P15 | Track deliberate account picks and replacement in WindowLogin traces (#1797) |
| `8c9c8ef27` | #1837 | 1.0.72 | missing | P37 | Show an automatic model fallback in the blue switch bubble (#1837) |
| `819f9a108` | #1824 | 1.0.72 | obsolete | no port: Docs, roadmap or README only | Measure how much history each store compaction rewrites (#1824) |
| `554923c1d` | #1823 | 1.0.72 | missing | P69 | fix(sandbox): remove SecurityServer Mach lookup, strip /dev/shm execute, narrow resolv.conf grant (#1823) |
| `416a61f2a` | #1859 | 1.0.72 | missing | P65 | Agree on the Linux hotkey owner in setup and the window (#1859) |
| `7df130274` | #1860 | 1.0.72 | partial | P39 | Tune gesture thresholds and tab drag intent through the client profile (#1860) |
| `5ce6f4e99` | #1707 | 1.0.72 | missing | P30 | Validate loaded policy while the desktop window is hidden (#1707) |
| `8cdd6b62f` | #1888 | 1.0.72 | missing | A1888 | Align the LoopPass walk with recovery notices and session-only stops (#1888) |
| `270eecca3` | #1871 | 1.0.72 | partial | P39 | Use the profile's sign-in ownership messages on the account card and Enter (#1871) |
| `bfcdd563e` | #1879 | 1.0.72 | partial | P39 | Read phone menu and back bar geometry from the UI profile (#1879) |
| `f5c1a4d5c` | #1900 | 1.0.72 | missing | P3 | Retire Claude's resume fallback after this process answers a turn (#1900) |
| `e7ef603e4` | #1870 | 1.0.72 | missing | A1870 | SessionLife: preserve work history across loads and check the server flag separately (#1870) |
| `1c5532a21` | #1773 | 1.0.72 | missing | P2 | Merge pull request #1773 from robotgamedevelopers/rowan/ag-mcp-deny |
| `ca98d849a` | #2043 | 1.0.72 | obsolete | no port: Tests only | Merge pull request #2043 from robotgamedevelopers/emma/fix-voice-window-unit |
| `7263189c7` | #2044 | 1.0.72 | partial | P1 | Merge pull request #2044 from robotgamedevelopers/emma/grok-child-batches |
| `241fa078f` | #2045 | 1.0.72 | partial | P1 | Merge pull request #2045 from robotgamedevelopers/emma/fix-grok-idle-no-text |
| `44a199601` | #2046 | 1.0.72 | partial | P1, P25 | main green: nexus_child_batch served safely and without a ceiling; session lines carry their pip (#2046) |
| `29b9a7a20` | #1914 | 1.0.72 | missing | P63 | ios: the device's ssh key in the Keychain, this device only, moved from its file the same key (t-edge-4) (#1914) |
| `a4e97a45b` | #1861 | 1.0.72 | missing | P68 | wall: a configured directory that is a link is never granted as its target (#1861) |
| `24ecb592f` | #2048 | 1.0.72 | obsolete | NOT APPLICABLE (Aurora c6b692964): v1 Python Turn args-copy; v2 has no such class | driver: a turn's copy of args never shadows Turn.grok_batch (#2048) |
| `36a55f58f` | #2049 | 1.0.72 | missing | P56 | Merge pull request #2049 from robotgamedevelopers/rowan/ai-git-identity-env |
| `f9cfc9c72` | #2051 | 1.0.72 | partial | P1 | grok: a child worker's session/new is the parent's, by one constructor (#2051) |
| `66ff0ab79` | #2052 | 1.0.72 | missing | P9 | driver: a turn the driver's own code fails is said as its exception (#2052) |
| `a184ef255` | #2050 | 1.0.72 | obsolete | NOT APPLICABLE (Aurora c6b692964): v1 Python Turn args-copy; v2 has no such class | driver: a turn takes only the args it names, so none can shadow its own (#2050) |
| `34d0b401a` | #2054 | 1.0.72 | partial | P1 | rpc driver: Grok child batches survive a driver restart and end with their real cause; GrokChildBatch model (#2054) |
| `35d0a3489` | #2057 | 1.0.72 | missing | G2 | ci: a macOS build directory whose Xcode SDK is gone is configured afresh (#2057) |
| `27cd7648f` | #2056 | 1.0.72 | obsolete | no port: Release version bumps | release: 1.0.72 (#2056) |
| `65c69c650` | #2058 | 1.0.73 | obsolete | no port: v1-only internals with no v2 counterpart | deploy: the policy runtime takes every module pyproject names, or is put back (#2058) |
| `01058c7a5` | #2059 | 1.0.73 | obsolete | no port: Release version bumps | release: 1.0.73 (#2059) |
