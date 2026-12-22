# 12. The v1 parity suites: the real inventory (2026-12-22)

From the cold review of PR #2146 (the parity CI job), which read the base checkout at `e78f32ba9` and the PR's own CI run 50990446697 on hetzner-3-2 (configure 1 s, build 59 s, tests 4 s). The suites live under `tests/behaviour/v1-parity` and are built only with `-DNEXUS_V1_PARITY_TESTS=ON`. Until #2146 no CI job built or ran them.

Counts: the table has 68 rows. 5 pass, 20 fail with no mark saying they are expected to, and 3 are split between a passing and a failing test (so 8 tests pass and 24 fail). 38 are marked expected to fail in CMake and were not run in that CI run. 2 never run (row-41 is skipped at configure; row-67 has no CMakeLists.txt). One marked suite, health, is recorded as passing 147/147 in `docs/v2-v1-coverage.md`, so its mark is probably stale.

State key:
- **passes** / **FAILS, unmarked**: measured in run 50990446697.
- **marked, not run**: CMake says it is expected to fail and the PR excluded it, so it was never run. Coverage-doc figures are quoted where they exist.

| Suite (test names) | v1 behaviour covered | Marked in CMake? | State today | Swap gate |
|---|---|---|---|---|
| asked | nexus_asked tool | yes | marked, not run | 1 (row 1.8) |
| board | the board: sections, visibility, ids | no | passes | 1 |
| bus-blob | bounded bus storage, wake limits | no | FAILS, unmarked | 3 (rows 3.1, 3.9) |
| bus-lease | at-most-once delivery across the lease | yes | marked, not run | 2 (row 2.10) |
| cairn | nexus_cairn notes | no | FAILS, unmarked (needs nova-cairn on the runner) | 1 (row 1.5) |
| child-batch | nexus_child_batch for Grok | no | FAILS, unmarked (14/16; stale limit of 256) | 1 (row 1.8) |
| duty | nexus_duty presence | no | passes | 1 |
| health | nexus_health, nexus_version | yes | marked, not run; coverage doc says 147/147 | 1 (row 1.7) |
| merge | /merge, /close all | yes | marked, not run | 4 (row 4.15) |
| notices | notify and friend notices | yes | marked, not run | 1 (row 1.6) |
| own | nexus_own, ended-work notice | yes | marked, not run | 1 (row 1.9) |
| registry | nexus_registry, nexus_config | yes | marked, not run (doc: 66/83; #2142 reports 79 cases with 2 named differences) | 1 (row 1.5) |
| reserve | nexus_reserve | yes | marked, not run | 1 (row 1.5) |
| restart | the person's /restart | yes | marked, not run (doc: 8/14; #2144 reports 20 pass) | 2 (row 2.9) |
| roadmap | nexus_roadmap | yes | marked, not run | 1 (row 1.5) |
| rough-edge | nexus_rough_edge | yes | marked, not run | 1 (row 1.8) |
| sandbox | nexus_sandbox | no (the .cpp says yes) | FAILS, unmarked (`--as` passed, hint text) | 1 (row 1.5) |
| session-name | `name`, `show sessions` | yes | marked, not run | 1 (row 1.6) |
| source | nexus_source | yes | marked, not run | 1 (row 1.8) |
| stop | /stop, stay stopped | yes | marked, not run (doc: 101/102) | 2 (row 2.9) |
| tab-address | bus_send addressing, reply_to, receipts | yes, with a label | marked, not run | 1 (row 1.6) |
| timers: v1_parity_timers / timers_current_v1 | timed messages at/in/every | no | FAILS, unmarked (1 stale case) / passes | 1 |
| ui | nexus_ui | no (README says the strict test fails) | FAILS, unmarked (54/60; #2143 reports 60 with 6 named differences) | 4 (row 4.16) |
| usage | /usage | no | passes | 1 |
| ws-tools | nexus_sprint, nexus_tools, go_cache_clean | no (the .cpp says yes) | FAILS, unmarked | 1 (rows 1.5, 1.7) |
| row-02 | Antigravity asks nexus for every MCP call | no | FAILS, unmarked | 2 |
| row-03 | Claude --resume fallback retired after an answered turn | no | FAILS, unmarked | 2 |
| row-04 | throttles end the turn as rate-limit | no | FAILS, unmarked | 2 (row 2.8) |
| row-05 | toolbox failure shown during a held call | yes | marked, not run | 2 |
| row-06 | one catalog-refresh rule across harnesses | yes | marked, not run | 2 |
| row-07 | Muse images on prompts, steers and results | no (README says yes) | FAILS, unmarked | 2 |
| row-09 | a driver's own failure said as its exception | yes | marked, not run | 2 |
| row-11 | Grok billing "Internal error" = out of credits | yes | marked, not run | 2 (row 2.8) |
| row-12 | Johnny's walls (#1010) | yes | marked, not run | 2 (rows 2.1, 2.2) |
| row-13 | restart notice only after a real restart | yes | marked, not run | 2 (row 2.9) |
| row-14 | server writes nothing into a conversation (#1005) | "Expected red" | FAILS, unmarked | 2 |
| row-16 | Grok and Antigravity walled on Linux | yes | marked, not run | 2 (rows 2.1, 2.2) |
| row-17 | /agents and post-switch "go on" | yes | marked, not run | 2 (row 2.11) |
| row-18 | Muse wonder sub-agent at medium effort | yes | marked, not run | 2 |
| row-23 | stopped kinds, human removed | yes | marked, not run | 2 (row 2.9) |
| row-24 | overdue message says how late it is | no | FAILS, unmarked | 2 (row 2.7) |
| row-26 | a cut turn's messages returned | yes | marked, not run | 2 (row 2.10) |
| row-29 | per-session wakes, notification click | no | FAILS, unmarked | 2 and 4 |
| row-30 | UI comes from the server | yes | marked, not run | 4 |
| row-32 (views, window) | refused live UI edit said back | yes | marked, not run | 4 (row 4.16) |
| row-33 | sessions in a tab | yes | marked, not run | 4 |
| row-34 | Load (Cmd-L, /load), archive question | yes, with a label | marked, not run | 4 |
| row-35 (views, sessions) | slash commands, history | yes | marked, not run | 4 (row 4.15) |
| row-36 | prompt and transcript paste, nudge | "Expected red" | FAILS, unmarked | 4 (row 4.5) |
| row-37 | model fallback in the switch bubble | yes | marked, not run | 4 |
| row-38 | session menu dots in cursor colours | no (the .cpp says yes) | FAILS, unmarked | 4 |
| row-40 | narrow header | yes | marked, not run | 4 |
| row-41 | server terminal mouse reports | – | never runs (skipped at configure) | 4 (row 4.19) |
| row-42 | per-dashboard profiles | no (the .cpp says yes) | FAILS, unmarked | 4 |
| row-43 | commands against uploads | yes | marked, not run | 4 |
| row-45 | broken session red at once, recovery owed | no | FAILS, unmarked | 2 and 4 |
| row-46 | output window state goes with the session | yes | marked, not run | 4 |
| row-47 | one-symbol inline math | no | passes | 4 |
| row-51 (v1 / v2) | whole-line log gathering | v2: "fails until ported" | v1 passes / v2 FAILS, unmarked | 3 |
| row-52 | startup push deferral | yes | marked, not run | 3 |
| row-53 | refuse writes when committed journal bytes are missing | no | passes | 3 |
| row-54 | housekeeping at most once across swaps | "fails until the port" | FAILS, unmarked | 3 |
| row-55 | entry at_ms | yes | marked, not run | 5 (row 5.3) |
| row-65 (v1 / v2) | one Linux hotkey owner | v2: "fails today" | v1 passes / v2 FAILS, unmarked | later (Linux) |
| row-67 | Prax main pin keeps v1's keyboard commits | – | never runs (no CMakeLists.txt) | 4 (row 4.3) |
| row-68 | wall root through a link holds nothing | yes | marked, not run | 2 (row 2.2) |
| row-69 | macOS wall profile Mach-lookup floor | no | FAILS, unmarked | 2 (row 2.2) |
| row-70 (signing, reload_gate) | renderer update library validation | no (README says it fails) | FAILS, unmarked (both) | 4 (row 4.18) |

The "Swap gate" column is the coordinator's first placement, to be checked when each gate's acceptance row is tightened to name its suites.

## The design the review recommends for the CI job

1. One label per test, `v1-parity-expected-fail`, set in the suite's own CMakeLists.txt.
2. The gate step runs `-L '^v1-parity$' -LE '^v1-parity-expected-fail$'`.
3. An inverse step runs the marked tests and fails, naming the test, when one passes, so the mark is removed in the change that ports the feature.
4. A 2-minute limit, building only the parity tests.

WILL_FAIL is not used: these tests return 2 for a missing fixture or bad arguments, which WILL_FAIL would count as the expected failure.
