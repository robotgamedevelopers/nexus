# Nexus v1 coverage for v2

The comparison starts at v1.0.0 and ends at main 73f5e722b, including changes after 1.0.80. The v2 code baseline is e6e828270. The unit is a first-parent change, including the work brought in by a merge. The three ranges below cover 635 changes once each. A change can have several destinations.

Use the [milestone](ROADMAP.md#milestone-v2-nexus-20) for status. A reference here assigns work for review. Close parity work with a passing scenario on the integrated build or a documented replacement decision. Keep historical release tags, test infrastructure and unmerged proposals distinct from shipped features.

For the December 21 follow-up see the [parity roadmap](v2-parity-roadmap.md) and [assigned inventory](parity/coverage.md).
The earlier comparisons below retain their original v2 baselines. In particular, P49 describes a driver operation.
The current typed `/restart` restarts only the window.

## What would let us switch?

1. Try the [Mac desktop](v2-desktop-handoff.md) beside v1 with separate data. Prove the roster, two live providers, switching, stop, held messages, restart, usage and reopen. Test a live customization, refusal and undo.
2. Check the tools people use every day against the integrated broker. Include a remote job that outlives a turn, a lost connection, accurate receipts and recovery without duplicate execution. Resolve secret grant differences before migrating affected setups.
3. On disposable state, interrupt migration and prove recovery in both directions. Include writes after the switch. The [build default](../app/migration/CMakeLists.txt) refuses live cutover. Track all ten findings in ws-v2-cutover.
4. Test a clean independent install before sharing. Use the [fleet placement design](v2/fleet-child-placement.md) for remote scheduling, failure and recovery. A clean install and cross-installation collaboration are distinct tests.

## Branches and measured gaps

On December 20, 408 open pull requests targeted v2, including eight drafts. Several cover the same code. Compare the branch with the integrated runtime before taking a patch. The [28 pinned port heads](v2-port-heads.tsv) include a stop fixture already matching v2. The old F3 report is also stale. The engine now checks the caller and looks up the grant in app/engine/engine.cpp.

Three focused Mac comparisons at e6e828270 exercised the broker with recorded v1 cases and synthetic fixtures. These counts apply to those tests alone.

| Tool | Passed | Failure | Candidate |
|---|---:|---|---|
| UI customization | 0/59 | No nexus_ui in tools/list | c900cefbf |
| Board | 6/288 | The broker rejects board actions | 899f590f4 |
| Fleet registry | 0/83 | Unexpected helper replies and rejected fields | 0626bac22 |

### December 21 integrated build

The Linux comparison for #2136 passes three of nine frozen suites, up from two on `c335f8dd6`. Rows count different units and some tests exercise additional checks. Keep the original comparison separate from the current v1 behavior tests. Each uses a fixture or synthetic provider. A green row does not establish production readiness.

| Workflow | Passed | What remains |
|---|---:|---|
| Board | 288/288 | Exercise two live sessions. The test follows the ID returned by the post. |
| Health | 147/147 | Check live status under load. |
| Timers | 168/169 | The frozen comparison refuses message 51. Current v1 accepts it since `984a1acd4`. The separate `timers_current_v1` test passes 170/170, including persistence. |
| Duty | 48/48 | Peer IDs match across receipts, stored messages and prompts. Verify a live handoff. |
| UI customization | 54/60 | [Six recorded differences](../tests/behaviour/v1-parity/ui/README.md) include setting names, supported roots and additional locks. Verify live paint and undo after reopen. |
| Registry | 66/83 | Remaining differences include grants, redacted diagnostics, server-owned flags, tool schemas and helper availability. Verify installed changes across restart. |
| Stop | 101/102 | V2 holds mail on the bus. A driver receipt requires a durable driver acknowledgment. Seven more rows are fixture data only. |
| Restart | 8/14 | Idle child setup now works. Six replies differ. Keep prompts and peer-mail notices accurate during a pending restart. Another 24 rows are fixture data only. |
| Child batches | 14/16 | The old schema and one refusal expect a limit of 256. Current v1 accepts larger batches. Verify the production project tool connection and real worker launch. |

The desktop test starts scripted Claude and Codex processes and reopens their conversations on a fresh server. The bridge test preserves a driver PID across engine instances within one parent. The supervisor also has an independent rollback test with a real child process. A production upgrade still needs to transfer store ownership and driver I/O across application processes. See [Mac acceptance](v2-desktop-acceptance.md) for the remaining desktop checks.

Stop and restart now enter through the desktop command queue with mock drivers. The batch driver test admits 1,500 tasks with 1,024 running and 476 queued. It does not exercise remote placement. Keep these roadmap items open until the live workflows are verified.

To repeat the comparison, configure with `-DNEXUS_V1_PARITY_TESTS=ON`, build the test executables and run this in the build directory.

```sh
ctest --no-tests=error -V -R '^v1_parity_(board|health_test|registry|timers|stop_test|restart|child_batch|duty_test|ui)$'
```

### December 21 parity branch

On Vision, 211 selected Linux regression checks passed against the application at `c6a29560c`.
The nine original comparisons now pass in two suites. The change from the earlier three is confined to
the two board posts for which #2128 removed the refusal. Preserve both comparison points.

| Suite | Result against the frozen behavior | Current interpretation |
|---|---|---|
| Board | 286/288 | Both the shared and private posts above 50 now succeed. `board_current_v1` checks the new replies and distinct IDs, 288/288. |
| Timers | Old pending limit differs | `timers_current_v1` accepts the 51st, 170/170. |
| Child batches | 14/16 | The 256-task limit is obsolete. Keep checking task admission separately from running capacity. |
| Health and duty | Both pass | Controlled callers. Verify production handoff. |
| Stop, provider restart, registry and UI | All four have differences | Use A3, C2 and D1 in the [roadmap](v2-parity-roadmap.md). Window-only restart needs its own path. |

The new bus and jobs regressions failed before the change and passed after it. They exercise more than
50 open notes without losing the short view and 33 work declarations across a ledger reload.
Run `ctest --test-dir build --no-tests=error -R '^(board_current_v1|timers_current_v1|app_bus_test|app_jobs_test)$'`
after building the respective targets with v1 parity enabled.

### Parity implementation on December 21

Vision tested the Linux application at `a612c54e4` on [PR #2138](https://github.com/robotgamedevelopers/nexus/pull/2138).
The [test-by-test ledger](parity/2026-12-21-results.tsv) records the following runs. A dash means the test
was outside that group. Four tests belong to both current groups, so the totals overlap.

| Column | Run | Passed | Failed |
|---|---|---:|---:|
| `selected` | Core, desktop, engine, drivers, sync, broker and related regressions | 224/224 | 0 |
| `v1-parity` | Current CTest group with the exact label `v1-parity` | 43/83 | 40 |
| `previous-v1-parity` | Same label at `7e9aa93c8` | 12/74 | 62 |

Among the original 74 tests, 34 now pass. Nine additional tests also pass. The intermediate 83-test run
before the final changes passed 34. Keep the older expectations visible when comparing results.

- The board, timer and child batch comparisons still expect limits removed in v1 #2128.
  All three corresponding `current_v1` tests pass. Row 47 changed from passing to failing. Three cases
  expect substitutions inside formulas, whereas the [agreed text rule](ui-spec/04-transcript.md)
  recognizes single symbols and leaves those formulas literal.
- The [desktop child test](../app/tests/engine_desktop_child_agents_test.cpp) exercises nine agents,
  two background programs and the active turn. Health separates the two counts, the badge reads nine,
  and another session stays at zero. Scripted Codex tests cover missing terminal events and delayed replies.
  A live Codex session and physical Mac presentation remain unverified.
- The [command inventory](parity/keys.md#typed-command-inventory) has routes for 19 of 24 commands.
  Finish the remaining five and verify partial routes. In particular, check for duplicate dispatch if
  the process stops during a merge. Stop, restart, registry, UI and provider differences remain open.
  Follow the [application roadmap](v2-parity-roadmap.md) before switching the working desktop.

### Separate work

For migration, review #1433 (C1), #1419 (C5), #1423 (H3), #1417 (H4) and #1412 (N1) together. They modify the same handover paths. The standalone tests use synthetic v1.0.38/39-era data. A switch from current v1 still needs a separate rehearsal.

For game hosts, compare draft #1306 (de510b4ef) with the separate isolation branch (7c5211838). The example launcher exercises a C interface. A real game must validate decisions before applying them. Try a legal move and an expired turn in Virtual Go, a command against a stale world snapshot in Nova Stella, and late paddle input in Ping Pong. Verify that the simulation continues while the AI is silent.

## Changes since the previous inventory

The 65 entries below follow main after 01058c7a5. The version column groups changes by the next release commit. Each short task name expands to `t-v2-<name>` in [roadmap.sexp](roadmap.sexp). The eight fleet tasks are in their own v2 table. The Forgejo proposal remains marked for later.

| Through | Main | PR | Destination |
|---|---|---|---|
| 1.0.74 | 0499dc578 | #2061 | Existing team-works table |
| 1.0.74 | 71334bca5 | #2072 | grok-results |
| 1.0.75 | 5696c8466 | #2075 | grok-results |
| 1.0.76 | b82e11fca | #1818 | input |
| 1.0.76 | 9649e4b3a | #1940 | input |
| 1.0.76 | 7c65ce372 | #1724 | checks |
| 1.0.76 | f9d705315 | #1965 | checks |
| 1.0.76 | 7ec911b36 | #1918 | restore |
| 1.0.76 | b8713e11d | #1941 | restore |
| 1.0.76 | 0d159ce01 | #1858 | nightly |
| 1.0.76 | 6ed214d39 | #1890 | nightly |
| 1.0.76 | 002fa39c7 | #1972 | checks |
| 1.0.76 | 278bc74f7 | #1973 | control |
| 1.0.76 | c9e7d8d99 | #1902 | input |
| 1.0.76 | cf3aa85d3 | #1716 | mobile |
| 1.0.76 | 0fa29e036 | #1949 | nightly |
| 1.0.76 | 2789cc01c | #2078 | control |
| 1.0.76 | c7c0f4807 | #2079 | deploy-login |
| 1.0.76 | e93de2594 | #2080 | Version only |
| 1.0.77 | cf0baa87b | #2081 | nightly |
| 1.0.77 | 8230030c8 | #2083 | mobile |
| 1.0.77 | b74f35a7e | #2082 | identity |
| 1.0.77 | a82f511e5 | #2084 | grok-tools |
| 1.0.77 | 6ee2ae5f3 | #2085 | deploy-login |
| 1.0.77 | 1cddd98de | #2086 | grok-tools |
| 1.0.77 | 8bab24bcf | #2087 | grok-tools |
| 1.0.77 | b49725b23 | #2088 | wall |
| 1.0.77 | 6ae51a5ae | #2089 | input |
| 1.0.77 | 99989672d | #2090 | grok-tools |
| 1.0.77 | a6a3c4b83 | #2091 | identity |
| 1.0.77 | 09215b643 | #2092 | muse |
| 1.0.77 | 4a7f49823 | #2093 | identity |
| 1.0.77 | 86902f63b | #2094 | stall, restart |
| 1.0.77 | 279cf3c1e | #2095 | grants |
| 1.0.77 | 631d774b5 | #2097 | input, checks |
| 1.0.77 | 749a6e8f5 | #2096 | Forgejo proposal (t-v2-forgejo-tool) |
| 1.0.77 | e6ded74b0 | #2099 | codex, jobs |
| 1.0.77 | 836949580 | #2100 | children |
| 1.0.77 | b7ceed2eb | #2101 | jobs |
| 1.0.77 | 72e298024 | #2102 | agy |
| 1.0.77 | 22b34c2c2 | #2103 | codex |
| 1.0.77 | 9aa0d3be4 | #2104 | stall |
| 1.0.77 | bcdcbcf04 | #2105 | children |
| 1.0.77 | bb0874249 | #2107 | restart |
| 1.0.77 | 076cbed36 | #2106 | fleet-plays |
| 1.0.77 | 605aae250 | #2108 | jobs |
| 1.0.77 | 7a71968ca | #2111 | fleet-plays |
| 1.0.77 | 47f7583de | #2110 | stall |
| 1.0.77 | 680436fea | #2113 | checks |
| 1.0.77 | 891ecba74 | #2112 | wall |
| 1.0.77 | d978f002c | #2114 | children |
| 1.0.77 | d4e62d673 | #2109 | wall |
| 1.0.77 | 8bd9b5b54 | #2115 | children |
| 1.0.77 | b5f7bab6c | #2117 | identity |
| 1.0.77 | 52c3cf58c | #2118 | agy |
| 1.0.77 | 772c9ba61 | #2119 | Version only |
| 1.0.78 | b39265209 | #2120 | grants |
| 1.0.78 | f7da68f79 | #2121 | Version only |
| 1.0.79 | 018b40f0d | #2122 | agy |
| 1.0.79 | 8208ed488 | #2123 | Version only |
| 1.0.80 | 1f4d53edf | #2124 | identity |
| 1.0.80 | 6f6b54693 | #2125 | Version only |
| after 1.0.80 | 71006c6cd | #2126 | Fleet placement (fp-hosts through fp-remote-claude) |
| after 1.0.80 | e4d62886f | #2127 | muse |
| after 1.0.80 | 73f5e722b | #2128 | capacity |

### What changed

- **grok-results** — Keep Grok child results across parent cancellation, completion and idle reader changes. Exercise 64 native workers, refill on free slots, preserve queued result prompts without a wake flag, and distinguish a later cancellation after resume. A refused parent tool can end that turn with a reason without replaying it or breaking the session. Give board guidance without taking an action. Paid extra usage continues silently.
- **grok-tools** — Give Grok workers their project tools and report cancellation accurately. Run a real child with the project tools. Allow the exact served bare name via use_tool, refuse lookalikes and keep the permission check. A cancelled plan is never successful work. No implicit worker deadline or empty failure reason.
- **muse** — Recover missing Muse approvals and queue commands when the host is full. Reconcile pending approvals after quiet and during bursts. Surface refusal. Retry transient admission pressure with fresh IDs and bounded pacing while consuming the stream, including steer, model selection and approval decisions. Respect permanent refusals. Retain large notification bursts.
- **codex** — Show why a Codex turn failed and keep the host and children on a refused turn. Exercise a refusal with live workers and a later recovery on the same driver. Include remote job status in the return summary. Check the supervisor trace.
- **children** — Choose supported child models and effort, count workflow agents and show current children. Replay Claude, Codex, Muse and Grok choices with medium as default. Check the shared instructions, actual nested workflow count, and delayed friend notes against who at delivery. Keep Antigravity’s tier constraint visible in t-fa-child-model-effort.
- **agy** — Expose one Antigravity project server and map pro to Gemini Helium. Write room config after opening the session. Accept the vendor’s matching hashed alias, reject near misses, avoid duplicate tools and use supported child tiers only.
- **capacity** — Queue excess Grok work beyond 1,024 running children and remove arbitrary item counts. Submit 1,500 tasks and refill the 476 waiting. Exercise 500 wakes, 200 timers, 500 board notes, 40 declarations and over 4,096 retained wake notifications without losing a turn. Keep resource scheduling separate from acceptance.
- **control** — Let close and clear win over work, held mail and account state. Preserve a queued join across steering. Test blocked and busy sessions. Check the resumed notice before goal prompts and normal steer completion while a goal waits. Distinguish explicit close and clear from stop.
- **stall** — Report quiet and unconsumed turns as stalled, with truthful delivery receipts. Distinguish WRITTEN from DELIVERED. At the configurable defaults of two messages and 20 minutes, cover silence and output with no intake. Show count, age and next-turn backlog. Notify admins on stall and recovery without killing work. Exercise the reversed witnesses.
- **restart** — Restart another AI through fleet admin with an audit trail and preserved peer mail. Enforce the caller, target and stop rules. Clear queued prompts, owned work and children, resume the same conversation, name ended work and requester, and keep a person-stopped AI stopped. Test the live and last idle turn for bus queries, including stale callers. Distinguish this from window restart.
- **jobs** — Reconcile remote jobs on return, release confirmed unknown jobs and bound output. Check at turn start and end, back off idle sweeps, retain unreachable or running jobs and never relaunch completed work. Cap stored output at 1 GiB, report truncation, drain without blocking exit, and test a job reading its output and a surviving writer. Supersedes W1995’s proposed cap.
- **deploy-login** — Support forced-command deploy logins in an installed build. Verify per-AI routes and ownership, isolated staging, allowed stdin, an explicit timeout only, and refusal of shell, copy and unrelated routes. Check packaged policy lookup and audit metadata without command contents.
- **identity** — Keep the person’s Git and SSH identities out of all harnesses and fleet logins. Verify unattended Git without Keychain or prompts, per-AI fleet identity and host checks, and the SSH guard in every driver. Test current eligibility including hetzner-1 restored for CI and AI workers and crash still excluded. Keep exclusions in policy.
- **grants** — Resolve v1 named secret grants against the stricter v2 non-admin refusal before migration. Keep t-v2-secrets-exec-scope enforced. Document the decision for existing grants, caller vault fallback, individual names, server isolation and masked output. Test denial and safe migration with synthetic values. A v1 grant alone cannot expand v2 access.
- **fleet-plays** — Carry the packaged fleet play changes and scoped inputs into v2. Compare with nova-tools v2.0.152. Verify that omitting a push URL preserves prior configuration. Check named inputs alongside registry access, independent play and secret authorization, denial and redaction. Resolve the grant policy first.
- **wall** — Preserve driver processes during cleanup and allow required build inputs within the wall. Check pattern-based process cleanup, unexpected signal reporting, Metal toolchain access and path checks that distinguish sed and awk scripts from file operands, including long options.
- **restore** — Retain full config history and nested housekeeping exclusions. Restore by a new commit, preserve unpushed edits and allow undo after reconnect. Test deep keep markers and pins before deleting any candidate. See t-config-history-pruning.
- **input** — Switch tabs once per press and retain the scroll, sign-in and notification regressions. Cover held shortcuts and focused strip arrows, touch velocity and caught taps, declined and learned login addresses, notification readiness and truncated replies. Include deterministic Linux fonts.
- **mobile** — Preserve the mobile link gate and the optional device SSH signing path. Verify the allowed link shapes and rejection of directory overrides. Keep the existing device key default until the optional signing path has device evidence.
- **nightly** — Recover unfinished fleet nightlies, keep unrelated runs and test first use on Mac and Linux. Exercise the 01:00–07:00 Eastern schedule, delayed triggers, owned-job cancellation, stalled install diagnostics, Mock first conversation and the optimized Linux window alongside the fast build.
- **checks** — Port v1 supervisor, policy, routing and board regression checks. Verify supervisor heap headroom on a full nightly, shipped Starlark load order and compile budget, GitRoutes walks with the Claude driver, sprint board publication before settled, and isolated policy, SSH and login tests.

## Split through v1.0.73

The [existing ledger](../PORTS.md#ledger-every-first-parent-commit-in-bb73e4f901058c7a) covers all 324 first-parent changes after bb73e4f97 through 01058c7a5. Keep its dated verdicts as a baseline. The [feature table](../PORTS.md#feature-table) supplies these checks.

| Inventory | Where to record the result |
|---|---|
| P1–P71 and the seven A rows | t-v2-ports and the existing feature tasks. Include the [point-release review](v2-v1-parity.md) and verify server wiring. |
| 66 task IDs beginning with t- | The same task IDs in roadmap.sexp. Keep v1 evidence separate from v2 acceptance. |
| S1–S8 | t-v2-baseline, including the packaged tools and usage display |
| G1–G2 and F1–F5 | t-v2-ports for build guards and findings, including the current disposition of earlier fixes |
| 89 W rows | t-v2-proposals. These were proposals. Compare W1995 with #2108 and W1218 with #2126 before taking action. |

## Early v1 baseline

These 246 changes run from 077c08daa through bb73e4f97 inclusive. Use t-v2-baseline for integrated checks. The groups index the source changes, including test and documentation updates. Use the latest behaviour where later work supersedes an early choice, such as tab repetition (#2089) and paid-usage notices (#2072).

### Window, input, quotes, help, notifications and terminals

fad8ae215, 5e5b91047, e2d522c5c, 5f61ee4d1, e0803b684, e45fde017, e4f98c4cc, 5e0a45b8f,
ebc9f4370, c64c328c8, 078571490, 78c4207b6, c37b322db, 2af73c248, e0bfff3de, d86d5f590,
080d84616, 6b0e9b0a9, 090f1d36a, ae1813c35, 28d70a4c9, 7841b9064, 1d5d514bc, bd1fda0d5,
1506abe63, 6a26d9680, 6593e7611, b74b3fef8, 032b52b7d, cdf8add9b, 8497d09df, a6763b01c,
dafcd4709, 1b97beed2, 7e8739b8b, 231f730bc, 68b6f7546, 7c3df4f9a, 1606e169e, a6fd43164,
9fa1a7d13, 36330ac7c, b5ff12495.

### Drivers, project tools, memory, model selection and sign-in

c6a0b54c1, 4219c8dcf, a38fc94c6, 7b4df6710, 1ec83b901, 285ec4de2, 77677b53e, 8149d552e,
ef443c022, 29d31064f, e655b51c8, dbb517c36, 318a24efa, 700f56bf8, 8ac4e0900, dab2c5bac,
443ac273e, cc32f05e4, d329720ec, dcc9dc4d4, 5f30d3e2b, 2ba11f7c0, cd5d71072, fd08f8212,
6396de047, 18eb5871f, 47dae1859, 7b67f5ab9, 68e014167, 758005bed, 1d84562f5, ae32ff61d,
09f8fa627, 473a82def, 63e52bdb2, 174bf877b, 00df1c489, b68987069, 6631910c9, 08593d055.

### Bus, duty, notes, return summaries and owned work

4ef09a55a, 7dd0507c2, 7b35bf1c6, ced7f943c, d4901cfc3, f2068093c, 1e2f65696, 0fbb3632c,
b966f1155, ca2bd9968, 8c628fba1, 8724b4c48, 4d743f182, 920fa0127, 0c6e38ced, e6a4ad69a,
18d38d921, 4749dbcb6, 598bef350, 7e2f503e7, 3216873e0, bb73e4f97.

### Broker, permissions, isolation and private state

3c02ec864, 6c606ed99, 2efd68020, 8ace8cf8c, 29d60382f, 2f5b0ce87, 22a56eaec, 78e8aa8c9,
edf872289, ab1b53fe3, 24c9ba4cc, e67a2f4fc, 0dc919050, 6542d9bef, 1d506a1bf, de1f0e72b,
db756e640, d882ad4a9, 1315c5b8f, b34a18126, 672525a1e, 6a82b9edf, a9e9da9fd, 27455918c.

### Service, configuration, handover, install and cleanup

58fc982de, 93d6e2fef, 522949749, b373fad9a, f4b87e319, c67028661, fafd92f15, 886a2095b,
e15aacd8a, 02d29c78e, 58518747b, 6883a287d, c6b467479, a01e863e9, a55c82198, cffb18b2e,
152367bad, 236516c52, 3f3d1d7ad, e00b478ef, 9914cd53e, 01368da0f, d1cf85d58, 7fa74afed,
24325f1e8.

### Platforms, touch and mobile link

5305fa63a, 5e0353e9d, dcea3c591, d69c0fc4f, 9d54daa0b, 4083b8fdd, 1a0251558, 54b23b6d0,
fecfaaa3d, 17057cc43, 1983a2aab, 0997a1ddb, 2ab136ac0, 4d3dc291d, f44173ed6, d730abbfd,
0efd7ab7f, 0fccca308, d9038cbdb, d2df5f121, 7e6f0a0b9, 541708968, f55b7f82d, 1ae01762c.

### Builds, test infrastructure, audits and follow-up fixes

e2553e661, fa37b41cd, 3b405c626, e9a130ddc, c5150d710, fb70eaa9f, dbfcecd47, fd67d025c,
6c99e9234, 7d706b222, 786416e60, 7c91b73ff, 1723401c4, ab52d0a35, e13a099c7, ffc5a56f1,
6a60cfc3a, a045e3a52, a8e61cccd, 19132bd25, d5406e6d4, e09b00487, 723aa6b3a, dabaf5305,
75823c4f5, 01717f04d, 7bfb1bf4a, fde43bee4, cd73d0c68, e6835ccae, 8d485620f, 0c997c311,
55a208b0f, dd5e3694b, c4660e9d7, d762d9b89, 01e32424f, a1dc1a635, bb42a6903.

### Release bookkeeping, documentation and plans

077c08daa, a21f03001, c0f20a119, 0d690ba99, 4f9557081, 5c649e1a5, 36cd7328c, 9f4092c9e,
61d327e37, 0d3e0d8a4, 7b7b29858, 028d62218, 2047bfd3c, 8adcff20d, 0ec852fd8, 876099a79,
bf34c7731, 6a9d846ef, 85836d8ff, f5959d156, 22c6aec5d, ecacd720b, 0e72bb965, cc0bd7d7b,
59a5a45f8, 5c4ad7b71, f76ff7e61, 8b58a2785, bd2447eab.

## Refreshing the ledger

Read the first-parent history at the new main revision. Review the merged changes inside each entry, including updates to the v1 roadmap itself. Add each new hash and its destination above. Verify that the combined hash lists from the early groups, the PORTS ledger and the latest table contain each first-parent hash exactly once.

```sh
git log --first-parent --reverse --format='%h %s' 077c08daa^..73f5e722b
git log --first-parent --reverse --format='%h %s' 73f5e722b..origin/main
```
