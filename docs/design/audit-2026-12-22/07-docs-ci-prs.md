# Audit 07: docs, CI and the PR queue (v2 at e78f32ba9)

Reviewer 7 of 7. Read-only. Checkout a detached worktree at `e78f32ba9` (#2136, 12-21). GitHub was queried with `gh`, read-only. Nothing was built or run locally.

## 1. Summary

- The docs count 11 of 12 core tasks as done, and the roadmap data agrees. But three of those "done" layers still have open high findings in the code: layer 5 (app side not wired), layer 8 (Linux SIGBUS, core.md H10) and Windows rescue (handle closing, core.md H13). Pass counts for the same suites differ between docs, and `v2-review-status.md` is 10 days stale.
- No v2 head has had a full green CI run since at least 12-11. At `e78f32ba9`, 5 workflows are red, and every red job is a runner fault (hetzner-2 and hetzner-3 lack `rustup`), not a test failure. No check is required on `v2`. The v2 TLC nightly (`core-models-v2`) has failed every night since 12-18.
- 409 PRs are open against v2. All are under the `gafferongames` login: 319 from emma, 50 rowan, 39 stella, 1 aurora. 408 are from 12-10 to 12-12. Suggested actions: 14 close-superseded, 13 close-duplicate, 10 keep, 372 park. Full list: `07-prs.tsv`.

## 2. Doc findings

Each finding gives file:line, what is wrong, and the correction.

### Overclaims

1. **docs/roadmap.sexp:810 and docs/v2-core-verification.md:3.** Layer 5 (held processes) is counted done. Its own note says the application side is not wired: `app/engine/engine.cpp:1401-1405` opens an in-process `held::Manager` with an empty table, and nothing sends a `ProcessRequest` to core. So AI sessions do not outlive an application swap, which is the layer's purpose. The note also says no task tracks this. **Correction:** say "core side done", and add a task for the app-side wiring, or count layer 5 as doing. The headline would then read 10 of 12.
2. **docs/roadmap.sexp:814 (layer 8 window, done).** core.md H10 is still open. `core/window/linux.cpp:148-153` checks the app's shm with `fstat`, then `mmap`s it. An app that shrinks the file after the check makes core take SIGBUS, and core is the layer that must never break. PRs #1370 and #1457 fix this and are unmerged. **Correction:** keep layer 8 done only with H10 named as an open exception, or land #1370/#1457.
3. **docs/roadmap.sexp:817 and docs/v2-core-verification.md:25 ("This closes the tenth task").** core.md H13 is still open. `core/platform/win32.cpp:1483-1484` calls `DuplicateHandle(..., DUPLICATE_CLOSE_SOURCE)` without first checking the sender's staged ACK. That can close a handle in an unrelated process that reused the PID. PR #1361 fixes it and is unmerged. **Correction:** name H13 as open under the Windows task.
4. **README.md:3.** It says v2 "does not yet build a real interactive `Nexus.app` window ... by default". This contradicts `docs/v2-desktop-acceptance.md:13-15`, which builds `nexus_unified_client_app` with default options, and `v2-unified.yml`, which builds Nexus.app and runs `macos_nexus_app_interactive_startup` on every push. **Correction:** say the default build makes Nexus.app, and that live-provider desktop acceptance is still open.
5. **docs/design/v2-review-status.md:1-6.** It is "Marked against `2e7726a47`" (12-11). It lists #1229, #1268, #1275, #1277, #1280, #1285, #1286, #1289, #1290, #1303 and #1327 as "not yet merged", but all eleven are MERGED. It still shows fable-whole H1 and whole.md H1 ("/tmp/nexus-engine-l6-<pid>") as OPEN, but `engine.cpp` no longer has that default: `state_dir` is required (`engine.cpp:1253`). Its totals (9C/53H open) are the only severity ledger and are 10 days old. **Correction:** re-mark it against `e78f32ba9`, or put "stale, do not use for status" at the top.
6. **docs/roadmap.sexp:387, 391, 394-396 (cutover C1, C5, H3, H4, N1).** Each says "Candidate #14xx ... Awaiting integration into v2". `cfde3ea19` (in #2134) integrated all five. **Correction:** mark them integrated, with the tests named. Do not mark them done, because cutover stays refused.
7. **docs/v2-v1-coverage.md:54.** It says "For migration, review #1433, #1419, #1423, #1417 and #1412 together". Those are already in v2 (`cfde3ea19`). **Correction:** drop the sentence, or point it at the remaining cutover tasks C2, C3, C4, H1 and H2, which have no PR.

### Contradictions between docs

8. **Unified test count.** `v2-core-verification.md:21` and `:27` say 204 selected unified tests. `v2-core-verification.md:45` says 205, at `b672e50fc`. `v2-desktop-acceptance.md:47` says "188 selected Linux passes". **Correction:** give one count per revision, with the revision.
9. **v1 parity counts.** `v2-desktop-acceptance.md:47` gives "Stop 83/96, Restart 8/14 and UI 46/59". `v2-v1-coverage.md:36-39` gives Stop 101/102, Restart 8/14 and UI 54/60. **Correction:** acceptance should link the coverage table, not copy older numbers.
10. **v2-core-verification.md:19.** "Both revisions had the same nine completed roadmap tasks" sits under a line 3 that says eleven are done. The nine is the count at those two older revisions. **Correction:** say "nine at the time (before the Windows rescue and link-salt tasks closed)".
11. **AGENTS.md:464.** It says ROADMAP.md "is committed with its tables empty (CI renders it from main)". On v2, `docs/ROADMAP.md` has filled tables (lines 25 onward), and `ROADMAP.md:15` is a hand-written headline. **Correction:** state the v2 rule.
12. **AGENTS.md:469.** "There is one branch: `main` ... never let work diverge on long-lived branches." `v2` is a long-lived branch with 409 open PRs. **Correction:** document `v2` as the exception and say when it ends.
13. **AGENTS.md:471.** "The repository is private until it is released." `gh repo view` reports visibility PUBLIC. **Correction:** update the line, or fix the visibility.
14. **AGENTS.md:474.** "No personal names anywhere in the repository." `roadmap.sexp` contains "Glenn" 199 times, `ROADMAP.md` 55 times, and `v2-review-status.md:8` names "Johnny". **Correction:** this is the owner's call. Either relax the rule or scrub the names.
15. **AGENTS.md:445 vs code.** "A unit test uses no real time, no sockets." `core/tests/daemon_test.cpp:4` repeats the claim, but the same file (labelled `unit` at `core/tests/CMakeLists.txt:55`) opens a real local listener and connects to it at lines 659-697. Also, `app_broker_test` (`app/tests/CMakeLists.txt:58`) has no `unit` or `functional` label, so `ctest -L unit` and `-L functional` both skip it. **Correction:** move those two cases into a functional test, and label `app_broker_test`.
16. **core/tests/CMakeLists.txt:208** names a workflow, `v2-nightly.yml`, that does not exist. The job is `core-models-v2` in `nightly.yml`. **Correction:** fix the name.

### Spot-checks of five "done" claims

| Claim | Where | Verdict |
|---|---|---|
| Link nonce salt and high-water file | sexp:820 | **Holds.** `core/link/session.cpp:77-92` reads `.highwater`; `core_link_epoch_test` is a unit test (`CMakeLists.txt:38`) with planted mutants (`:231-253`). |
| `secrets.exec` refused for non-admins | sexp:449 | **Holds.** It is in the broker, which is why rowan's #1838, a Go-tool patch, is marked superseded. |
| No TLC in PR CI | AGENTS.md "Tests", core.yml:20-23 | **Holds.** TLC runs only on push (v2-unified EngineGrant) and nightly. |
| Layer 5 held processes | sexp:810 | **Overclaim** (finding 1). |
| Layer 8 window and Windows rescue | sexp:814, :817 | **Overclaim** (findings 2 and 3). |

Also checked: whole.md H8 (app-signing trust on first use) is still open. `core/supervisor/cli.cpp:311-315` writes `trusted_keys` from a CLI seed when the file is absent. #1346 fixes it.

The "11 of 12 core tasks done" headline matches `roadmap.sexp`: only `t-n2-core-4-connection` is `:doing`. With findings 1 to 3, an honest count is 8 of 12 clean, plus 3 done with open highs.

## 3. CI status

**Workflows that run on v2.**
- Push to v2 and PRs: app, app-bus, app-cutover, app-drivers, app-edges, app-migration, app-security, app-starlark, app-store, app-sync, app-ui-kit, app-vault, app-window, core, game, game-fleet, game-sprint, game-views and v2-unified. That is 19 workflows.
- cancel-stale runs on v2 pushes and PRs. prax-upstream runs on PRs to v2 and on dispatch.
- ci.yml runs on any pull request (`ci.yml:36`), so it also runs on v2 PRs, but not on v2 pushes.
- `nightly.yml` (schedule, from main) runs `core-models-v2` against v2.
- Manual only: ios, models, watch, windows. tailscale and tailscale-windows are `workflow_call` from ci.yml.

**Head `e78f32ba9` (12-21 17:31Z), 22 runs.**

| Workflow | Result | Cause |
|---|---|---|
| core, app, app-bus, app-cutover, app-edges, app-migration, app-security, app-starlark, app-store, app-sync, app-ui-kit, app-vault, app-window, game, cancel-stale, prax-upstream (push) | green | |
| app-drivers | cancelled | The `windows-msvc` leg timed out at 2 min. The verdict job is green and titled "(not verified: 1 timed out at 2m)". |
| v2-unified | **red** | Linux legs: "hetzner-3 lacks rustup". macOS leg green. |
| game-fleet | **red** | "hetzner-3 lacks rustup" |
| game-sprint | **red** | "hetzner-2 lacks rustup" |
| game-views | **red** | "hetzner-2 lacks rustup" |
| prax-upstream (dispatch) | red | Report job against upstream Prax on b1/b2. It does not judge v2 code. |

**The last 12 v2 heads.** None was fully green.

| Head | Date | Green | Red | Cancelled | Notes |
|---|---|---:|---:|---:|---|
| e78f32ba9 (#2136) | 12-21 | 16 | 5 | 1 | All red jobs are the rustup runner fault. |
| c335f8dd6 (#2134) | 12-21 | 15 | 6 | 1 | Same fault (app-ui-kit and app-starlark too). |
| e6e828270 (#2076) | 12-15 | 18 | 2 | 2 | app-edges red; core cancelled. |
| 6ca54bb65 | 12-15 | 7 | 12 | 1 | |
| 15dd8d9fb | 12-15 | 2 | 18 | 0 | |
| c5e3fd43d | 12-15 | 1 | 2 | 17 | |
| ab213fd2d | 12-12 | 18 | 4 | 0 | app, core, app-drivers red |
| f1a40f353 | 12-12 | 1 | 0 | 19 | Superseded by the next push. |
| 954083897 | 12-11 | 19 | 3 | 0 | |
| 287b7dfc5, 90b79f68f, ee7a1f8ac | 12-11 | 0-2 | 0 | 19-20 | Superseded by the next push. |

**On the head failures.** hetzner-2 and hetzner-3 joined the pool on 12-20 without `rustup`. Every Rust-using Linux leg that lands on them fails in under 2 seconds. Since then, the Linux builds of v2-unified, game-* and app-starlark have not run on either v2 head. The Linux pass counts in the docs (53 core, 204/205 unified) come from manual runs on Hetzner and Vision, not from CI. The fix is fleet work: run `nova-fleet runner-packages` / `sdk-toolchain` on hetzner-2 and hetzner-3, or drop their nexus-build label until that is done.

**Nightly (main schedule).** 38 or 39 jobs fail every night from 12-18 to 12-21. `core-models-v2`, the only job that runs v2's TLC, failed in 2 seconds with one step on each of those nights (a setup fault). Its last green run was 12-16. So #2134 and #2136 merged with no TLC run, which `v2-core-verification.md:21` admits.

**Required checks.** None. The only ruleset on `main` and `v2` ("admins update, no force push, no delete", id 29333523) has no status-check rule, and admins bypass it. Open PRs #2026 (require each verdict by name) and #2031 (timed-out reads not verified) would add this.

**Excluded and flaky tests.**
- Every v2 workflow runs `ctest -LE '^nightly$'`.
- Moved to the nightly tier because they do not fit in 2 minutes:
  - core torture, chaos and load tests, plus `packaging_cutover_test` (`core/tests/CMakeLists.txt:210-214`);
  - on Windows only, three `core_daemon_functional_*` cases (`:123-125`);
  - `ui_kit_bench`, `app_sync_tlc_*_full` and `app_edges_identity_diff_100k`.
- v2-unified runs only a `-R` whitelist (`v2-unified.yml:80-81`, `:129-130`), not the whole suite.
- No test is labelled flaky, and nothing retries. ctest.sh fails on any skipped test.
- `app_host_check_bad_major` uses `WILL_FAIL` (`app/tests/CMakeLists.txt:83`), so a crash also passes. This is still open as fable-whole L13.
- Every job has `timeout-minutes: 2`. A leg that times out turns its verdict to "not verified", but the GitHub check conclusion is still green. At the head that hid one unverified Windows leg.

**Serialisation against the rule (one job per core; serial only for shared state, with the reason stated).**
- `core_chaos_network_test` (`core/tests/CMakeLists.txt:68`) and `packaging_cutover_test` (`:152`) are `RUN_SERIAL` with no reason given. Both are also labelled nightly. Open PR #1754 makes both parallel (OS-assigned ports, per-PID work dirs). Keep it.
- `game_sprint_reload_bench` (`scripts/sprint/CMakeLists.txt:117`) and `game_views_reload_bench` (`scripts/views/tests/CMakeLists.txt:22`) are `RUN_SERIAL`, give no reason, and are not labelled nightly. These are wall-clock benches in per-commit CI, the same fault that was fixed for `ui_kit_bench` (build-ci H2). Move them to `perf;nightly`.
- The `RESOURCE_LOCK *_planted_build` groups (core, app, bus, store, vault, migration) are justified: they share one build target.
- Test parallelism is `-j $TEST_JOBS`, which equals the core count. On Windows it is `$NUMBER_OF_PROCESSORS`. This matches the rule.

**Real time and sockets in unit tests.** `core_daemon_test` (finding 15) is the clear breach. `app_drivers_unit` runs `drivers_test --unit`; the real-time waits in that file (`:2061`, `:6055`) are in the functional half (`:7348-7358`), so the unit run is clean. `v2-review-status` drivers.md L4 ("unit tests use real processes, the filesystem and sockets") is still open.

## 4. PR queue

409 open PRs against v2, 8 of them drafts. The GitHub author of every one is `gafferongames`. By branch prefix: emma 319, rowan 50, stella 39, aurora 1. By date: 222 from 12-11, 182 from 12-12, 2 from 12-10, and 1 each from 12-15, 12-16 and 12-21. 395 have no computed mergeable state; 7 are mergeable and 7 conflicting.

**By area** (from title and changed paths): core 61, app services (bus/sync/store/jobs/edges) 51, wall/users/sandbox 41, scripts/Starlark/policy 40, TLA+ traces 31, vault/secrets 29, tests 28, CI 24, drivers 21, tool folds 14, migration/cutover 14, window/UI/mobile 12, broker tools 11, Prax port 9, other 23.

**How I decided.** For each PR I applied its diff, file by file, to a scratch index of the v2 head: does it reverse-apply (already present), forward-apply, or conflict? I read the v2 commit messages for PR numbers, checked the code for five findings, and clustered PRs by audit ID and changed-file overlap. Most PRs are partly conflicting. Many touch `game/`, which `040aa952d` renamed to `scripts/`. The integration merges rebuilt much of this code. File state alone rarely proves a PR superseded, so my default is park, not close.

| Suggested action | Count |
|---|---:|
| close-superseded | 14 |
| close-duplicate | 13 |
| keep | 10 |
| park | 372 |

**Close-superseded:**
- Integrated by #2134: #1399, #1414, #1434 and #1455 (`f23a4229c`); #1412, #1417, #1419, #1423 and #1433 (`cfde3ea19`).
- #2077: its roadmap row is already on v2.
- #1274: `host_has_grant` already fails closed (`engine.cpp:2846`).
- #1484: PR CI already runs no TLC.
- #1838: the broker already refuses the exec; the PR patches only the legacy Go tool.
- #1999: v1 replaced #1995 with #2108; port #2108 instead.

**Close-duplicate** (the one to keep in brackets): #1354 (#1450), #1383 (#1726), #1404 (#1519), #1401 (#1656), #1406 (#1528), #1408 (#1532), #1535 and #1544 (#1432), #1531 (#1427), #1486 (#1501), #1555 (#1610), #1380 (#1497), #1675 (#1765).

**The short list that still matters for finishing v2 (keep):**
1. **#2137** (stella, 12-21): keeps the paired Mac desktop open through remote link interruptions. This is the one open core task, layer 4. It is mergeable. Its 20 red checks include the same rustup runner fault.
2. **#1370 + #1457**: fix the Linux SIGBUS in core, core.md H10 (finding 2).
3. **#1361**: Windows `DUPLICATE_CLOSE_SOURCE` without an ACK check, core.md H13 (finding 3).
4. **#1346**: removes the trust-on-first-use app-signing root, whole.md H8.
5. **#1356** (secrets/no-env-print) and **#1449** (identity/id-keys): two security (b) rows that are still open on the v2 milestone.
6. **#1754**: removes the unexplained `RUN_SERIAL`.
7. **#2026 + #2031**: make the per-workflow verdicts required, so that a red or unverified v2 head blocks merges.

**Gaps with no PR at all:**
- the app-side held-process wiring (finding 1);
- cutover C2, C3, C4, H1 and H2;
- desktop acceptance with live providers;
- the runner rustup fix.

**Park (372).** These are mostly emma's 12-11/12 auto-hardening series (`harden-*`, `-Wconversion`, trace binding, `fix-parallel-test-collisions-*`), the Go-to-C++ tool folds, the Prax port, rowan's audit-r1/r2 ports and stella's 12-12 test-isolation series. Each needs a rebase onto the integrated code before review. I suggest bulk-closing the parked emma PRs after one sweep for security-critical items, because they now cost more to rebase than to re-derive. Each row's reason column in the TSV says why it is parked.
