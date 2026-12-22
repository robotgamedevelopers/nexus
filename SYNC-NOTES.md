# Syncs of main into v2

## v1.0.80, 2026-12-22

[PR #2158](https://github.com/robotgamedevelopers/nexus/pull/2158) merged at `0596a7694`.
It brought in 62 first-parent changes since v1.0.73, through tag `v1.0.80` (`6f6b54693`).
To check tag ancestry, run `git merge-base --is-ancestor v1.0.80 0596a7694`.

The legacy build keeps `NEXUS_V1_LEGACY=ON` and v2's Prax adapters. The window port
can now use the press-only tab switching in `src/view.cpp` and the matching
[UI configuration](docs/ui-configuration.md). By default, holding Left or Right
on a focused tab moves just one tab.
The driver notes retain v2's quota and delivery details alongside v1's live session
and stalled-turn rules.

The merge left `app/`, `core/`, `scripts/`, the rendered roadmap and the recorded
parity data unchanged. The [v1 change inventory](docs/design/audit-2026-12-22/15-v1-delta-since-1.0.73.md)
also lists four later merges outside this release.

## Sync of main (v1.0.73) into v2

Card F0.2 of the v2 flip. This is one merge of `main` at `01058c7a` (release 1.0.73, the v1 freeze point) into `v2` at `ab213fd2`, on branch `rowan/v2-sync-main-1073`. The split was `bb73e4f9` (12-04): main has 907 commits since then, and v2 has 423.

## The shape of the merge, and the rule applied

v2 is additive. It kept the whole v1 tree (`src/`, `drivers/`, `models/`, `tools/`, `policy/`, `tests/`) as the legacy build (`-DNEXUS_V1_LEGACY=ON`), and it put the rewrite in new directories (`core/`, `app/`, `scripts/`). Since the split, v2 deleted only two files (`.github/model-bins.py`, `.github/model-times.txt`) and edited 68 existing ones. Main never touches `core/`, `app/` or `scripts/`. As a result:

- **Main's v1 changes to the legacy tree are taken whole.** No v1 code is brought back from deletion, because v2 deleted none: the legacy tree on v2 is now byte-level v1.0.73, except for v2's own edits (the Prax compat layer `src/prax_compat.h`, the `NEXUS_PRAX_IS_UPSTREAM` guards, and the docs). This keeps the reference that the read-only importer (M1) and the parity rows are measured against. It also makes `merge-base(v2, main)` equal to the frozen main tip, which is F0.2's done check.
- **Every v1 behaviour change since the split is a port into v2's own code** (`app/`, `scripts/`, `core/`). None is done by linking the legacy code into v2. They are listed in `PORTS.md`.
- **The roster and identity code (for Stella: roster).** `app/engine` (hard-coded names, caller identity, owner from config) is untouched by this merge: main has no change under `app/`, so there is no collision to list. The v1-side roster changes main made (`@primary`, `primary-admin`, the `stopped` state, setup `--sandboxed`) live in `src/server` and `docs/`. They are listed in `PORTS.md` as port items for the roster work, not applied to `app/engine`.

The merge had 23 conflicted paths and about 80 hunks. Everything else merged cleanly, and the clean merges were taken as git made them.

## Conflicted paths, by area

| Area | Path | Taken | Why |
|---|---|---|---|
| engine/build | `CMakeLists.txt` | v2's (`include(cmake/prax.cmake)`) | v2 owns the Prax pin mechanism: two pins, `fork` and `main`. Main's single pin moves into it (next row). |
| engine/build | `cmake/prax.cmake` (not conflicted; edited to resolve the row above) | main's pin into v2's `fork` pin: `fd5c91c6` becomes `77764d7c`, with main's archive SHA-256 and its fork-pin comment | `77764d7c` descends from `fd5c91c6` (`fd5c91c6..77764d7c`: 84f3f94d, bcbb0269, 0b7660f7, c99549fe, 77764d7c, the UIKit/Android hardware keyboard and the macOS modifier repeat fix). v1.0.73's `src/` needs them, and v2's own ui-spec already names `77764d7c` as the toolkit pin. The `main` pin (`da2c9c6d`) is unchanged; see PORTS.md P-prax. |
| window/client | `src/main.cpp` | main's ToggleShow (Reverse) logic, calling v2's `praxAppWindowSurface` wrapper | Main's is a v1 bug fix in shared code. v2's change on that line is only the compat wrapper. |
| window/client | `src/frame_host.cpp` | both: v2's `#endif` (upstream guard), then main's `mirror.setKept(...)` outside the guard | Main added a v1 feature (sessions kept per tab). v2 added a guard. The two are independent. |
| window/client | `src/main_android.cpp` | both includes: `pr/compress_select.h` (main) and `prax_compat.h` (v2) | Independent additions. |
| window/client | `cmake/android.cmake` | union: main's `nexus_android_ime nexus_touch_pan`, plus v2's `prax::font_select` and its conditional `prax::app_android` | Each side's link needs are kept. |
| tests | `tests/voice/CMakeLists.txt` | union: v2's `prax::font_select`, plus main's `prax::svg` | Same as above. |
| tests | `tests/window/test_account_menu.cpp` | both: v2's `#endif`, then main's `/account` command | Main renamed the account picker's command, and its legacy view now expects it. v2's guard is kept. |
| CI | `.github/actions/windows-build/action.yml` | main's MSVC stale-build-dir guard added | A shared CI fix. v2 had removed nothing here. |
| CI | `.github/workflows/ci.yml` | hunk 1: v2's (names core's `core-models-v2`); hunk 2: main's concurrency comment | Hunk 1 is a v2 fact. Hunk 2 is main's fuller explanation of the same `concurrency` block, whose code is identical on both sides. |
| CI | `.github/workflows/cache-warm.yml` | v2's `only` list and `core` toolchains job; runner matrix is the union (v2's `vision-1..8` plus main's `hetzner2-1..8`); `macos` is main's (pinned per runner `mini-m5-1..3`, with the runner-name check) plus `submodules: recursive` | v2 owns the core job. Main's per-runner warming of the Macs is a v1 CI fix. |
| CI | `.github/workflows/nightly.yml` | hunks 1–3: v2's (`v2-models`, `v2-nightly-tier`, `v2-nightly-windows` replace main's `core-models-v2`); hunk 4: v2's `-DNEXUS_V1_LEGACY=ON`, plus main's `nexus_live_policy_tests` target and `ui_bundle_live_trace` family | v2's nightly on this branch is v2's design. Main's new legacy trace is added to the legacy build. |
| docs | `docs/roadmap.sexp` | union, by hunk (below) | Rows from both sides are kept. Main's factual updates to v1 rows are taken. |
| docs | `docs/ROADMAP.md` | v2's rule: the page is rendered by `nova-roadmap render` from the merged `roadmap.sexp`, with its tables committed. `check` says "up to date" (26 areas, 586 rows). | v2's roadmap owner asked for the rendered page. In `ci.yml`'s `roadmap` job (v2 branch only), main's empty-page guard is replaced by a `check` step (no drift). `roadmap-page-empty.sh` and `roadmap-publish` stay for main. The page is never merged by hand. |
| docs | `README.md`, `AGENTS.md`, `docs/{accounts,ci-tiers,coming-back,driver-protocol,house,policy,secrets,setup}.md` | both, by hunk (below) | v2's status notes and design links are kept, along with main's statements of v1 behaviour that is live. |

### Not resolved here, owned elsewhere
- **For Emma: the app workflow (F0.3).** Its failures at this head are listed in "Build and test" below. I made no change to the `app` workflow.
- **`docs/setup.md`, the "About you" bullet.** Main's text still says setup takes no admin/sandboxed option, which contradicts main's own `--sandboxed` text. This is outside the conflict hunks and is left as main has it. It belongs to the parity doc refresh (F0.4).
- **Raw Prax calls in main's new `src/` code.** They compile at the `fork` pin, the default. At the `main` pin (`prax-upstream`, not a required check) they may need `prax_compat.h` wrappers. That work belongs to the Prax port.

## Per-hunk notes: roadmap

### docs/roadmap.sexp, 16 hunks (numbered in the order they appear in the two-way conflict)

1. `:page`/`goal` lists, plus v2's whole block (the v2, patrick and nexus-2 roadmaps and the t-v2-*/t-n2-* tasks). Main's lists add only post-v2-fleet and before-login, and v2 already has both. Took v2's side: it is a superset and keeps v2's order.
2. friends-asked rows. Both sides added `fa-repeat-wakes`: v2 had a short text, main the full text naming nexus_bus_send and docs/notes.md, Timers. Took main's text, because this is a v1 row and main's is the factual one. Took main's new `fa-notes-per-session` row. Kept v2's `fa-hk-*` rows, which carry "(open v1 PR #929)" (v2's move-to-v2 note).
3. friends-asked cells: main added the `fa-notes-per-session` cell. Took it (union).
4. friends-asked tasks: main's new `t-fa-notes-per-session` (done, with evidence) plus v2's `t-fa-hk-*`, which carry the "Moved to v2, 2026-12-10" notes. Union, with main's task added first.
5. `pl-antigravity-sweep` row text. v2 has "Antigravity reuses model-effort discovery across sessions for 24 hours"; main has "Harness model lists expire daily; /update makes the next session refresh across every harness". Took main's: it is a later factual change to a v1 row (main commit 21062fdcc). The task title stays v2's and main's shared text.
6. `t-pl-muse-grant`: v2 has it as :todo; main has it as :done, retitled, with evidence (enroll.py, test_enroll.py, MuseGrantTrace.tla). Took main's: a factual v1 fix.
7. post-v2-fleet rows: v2 added `rf-gpu-lock` and main did not touch it. Took v2's.
8. post-v2-fleet cells: v2's `rf-gpu-lock` cell. Took v2's.
9. post-v2-fleet tasks: v2's `t-rf-gpu-lock`. Took v2's.
10. fleet-nexus tasks. Main added `t-fn-git-second-host`, `t-git-extra-routes` and `t-fn-git-route-bound`, and kept `t-fn-child-wall` and `t-fn-remote-exec` as :todo. v2 has those two as :doing with :progress, and v2's remote-exec note extends main's (it adds the PR #1220 and v2-mcp-ssh text; child-wall's note is identical). Union: main's three new tasks, then v2's child-wall and remote-exec.
11. The comment block above `before-login` ("Glenn, 2026-12-08 ..."): only main has it. Took main's.
12. before-login tasks. v2 has bare :todo for no-keychain and window-later. Main adds a note to `t-bl-no-keychain`, and has `t-bl-window-later` :done with a note and evidence. Took main's: factual v1 progress, and it is a superset.
13. parked rows: v2 added `android-links-browser` and main added `android-composers-kept`. Kept both, v2's first.
14. parked cells: kept the same two, both sides.
15. linux rows: v2 added `linux-needs-sandbox-first` and `linux-setup-undo-lines`; main added `overlay-toggle-zoom-linux`. Kept all three, v2's first.
16. linux cells: kept all three.

Checks on the result: there are no conflict markers, no id is duplicated, and every id in the `:roadmaps`/`:children` lists and every cell's task id exists. The v2 tree's own tool (tools/roadmap, built to /tmp) gives `render` OK and `check` OK: 24 areas, 571 rows, no drift.

### docs/ROADMAP.md, 12 hunks (all inside generated tables)

The page is rendered from the resolved sexp, using v2's page (`:2:`) as the base, so every line of v2's hand-written prose is kept. Main's prose outside the tables, compared with the base: its two new sections (Post-v2 fleet resources, The server runs before anyone logs in) are already on v2's page with the same prose; v2's before-login paragraph also adds "Carried from v1's roadmap (v1 #1162, #1163)". The only other change main made is the intro lines, covered next.

#### Page policy (decided: v2's rendered page, see table above; the empty-markers variant below was not used)

Main #950 (eef3cb2b7) commits ROADMAP.md with every nova-work marker pair empty. The tables are published on the `roadmap` branch, and ci.yml runs `.github/roadmap-page-empty.sh docs/ROADMAP.md`, which fails on any committed table. v2 commits the tables, and v2's ci.yml has no such check.

- `docs/ROADMAP.md` is what the brief asked for: v2's policy, tables rendered, `check` reports no drift.
- `docs/ROADMAP.empty-markers.md` is main's policy: v2's prose, main's two intro lines, every marker pair empty. `.github/roadmap-page-empty.sh` passes, and `render --dry-run` fits all 24 areas.

Use the second (renamed to ROADMAP.md) if the merged ci.yml keeps main's roadmap-page-empty step. That step is in ci.yml's conflict, not in these files.

## Per-hunk notes: prose docs



Hunks are numbered in file order, as in the worktree's conflict markers.

### README.md
- h1: main. Main rewrote the same paragraph as v2 (install line, "one question", fleet admin, all-sandboxed option); v2's sentence is a subset. The v2 status banner above it is outside the hunk and kept. A trailing space dropped.

### AGENTS.md
- h1: both merged. Took main's two new bullets (NEXUS_SILENT; display guard / NEXUS_TEST_DISPLAY) and v2's version of the ctest bullet, which adds "and core's, in `core-models-v2`".

### docs/accounts.md
- h1: both merged. max_subagents rows from main (default 1024, v1.0.44). old_homes row from v2: every limited driver gets it via `takesReadDirs` (claude, codex, grok, antigravity, muse). Main still had base's stale "Claude only" text, and main's own `src/server/home.cpp` gives it to all five.
- h2: main. v1.0.44 raised the limit to 1024 and deliberately removed the 2026-12-05 "32 max" quote, which v2 had folded in from 1.0.3x.
- h3: main. Muse's 64-slot clamp and the 1024 readout; v2's text is the pre-1.0.44 one.
- h4: v2. Its v1.0.35 prefix-size measurements; main has nothing in their place.
- h5: main. The locked usage card and the 20 s answer; v2's text is unchanged from base.

### docs/ci-tiers.md
- h1: v2. It adds "core's (core/models) in `core-models-v2`"; main is unchanged from base.

### docs/coming-back.md
- h1: both merged. The return-summary list now runs: 1 main's text ("why your last turn ended") plus v2's closing clause on restored collaborator availability; 2 v2's Collaborator availability; 3 Who is waiting; 4 main's expanded "What you left running" (named-once declarations); 5 main's new "Your other conversations not working now"; 6 main's "What you sent". "Your presence", outside the hunk, renumbered 6 to 7.
- h2: main. It adds `nexus_own release` of `ended-work-<n>`; v2 is unchanged from base.
- h3: main. It adds the driver's sweep of nexus_ssh jobs (every 10 min, at most 32, a dead wrapper's job is released); v2 is unchanged from base.

### docs/driver-protocol.md
- h1: main. `--max-subagents` defaults to 1024, with Muse's `min(n+1,64)`.
- h2: v2. The `server` features line adds `"mail"`/`"bsky"`, which main lacks; main's code has both (`src/server/bsky_call.cpp`, `mail_call.cpp`).
- h3: v2. The `house` row's "(when ... is named)" qualifiers, plus the `mail` and `bsky` request rows. Main's row is a subset.
- h4: main. It adds the wake display summary (16 results, 400 chars, `wake.json`); v2's line is contained in it.
- h5: main. The child-agents paragraph: label caps of 1024 (v2 said 64), `programLabel`, Muse and Antigravity model/effort resolution, Muse `target_missing` disown, Antigravity stall (`child_stall_ms`), and the Grok batch ledger. v2's text is the older v1 snapshot.
- h6: both merged.
  - nexus_health: main's text plus v2's `Meter:` line, made a closing sentence.
  - who/start: main's text (`@primary`, `stopped`, per-session child lines, session lines, `isAdmin`/`primary-admin`, status "both in one call") plus v2's 0%-credits start refusal (`zeroQuotaWindow`) and "held sessions wake automatically when `resetAt` arrives". Both are live in main's code (`drivers.cpp`, `supervisor.h` `limitWake_`).
  - friend notes: main's new kinds (`turn-ended`, `session-broke`, `off-duty`, `stopped`, flap coalescing, carry-over, `human` removed), plus these clauses from v2, each checked against main's `src/sync/friend_notes.cpp`: `blocked` kind; 0% notice (`zeroSaid_`/`zeroTold_`); "has now reached its turn" note to the sender; `immediate = true` hard changes skipping the 30 s coalescing; `reliesOn` overriding a kind turned off. The v2 clause listing `human` is dropped, because main removed that kind on 2026-12-11. The hard-change list and the reliesOn sentence are reworded to main's new kind names.

### docs/house.md
- h1: v2. "Five built-in house tools" matches the list as merged: source, version, rough_edge, asked, discord. Main's "Four things" is one short because the Discord bullet is in the list too.

### docs/policy.md
- h1: main. `tab_move_threshold` reworded and the new `tab_move_bias` row; v2 is unchanged from base.
- h2: v2. The socket sentence about Codex `GitGrant` sockets under `~/.nexus/git`; main is unchanged from base.
- h3: both merged. The credentials file is read by `nexus_github`, `nexus_ssh`, `git-connect` (closed host list, from main), `nexus_bsky`, `nexus_mail` and `nexus_discord` (from v2).
- h4: both merged. The `credentials` event row: ops `github`, `ssh`, `git` (main) and `bsky`, `mail`, `discord` (v2); the `host` field and `refused-host` sentence from main; the service fields and "always `ai`" from v2.
- h5: both merged. The `github_git` row is main's (`host`/`remote`); v2's added rows follow unchanged: `ssh_target`, `fleet`, `housekeeping`, `account_command`.
- h6: main. `/account` binds Command-Shift-Enter too.
- h7: main. `/stop all`, `/new <name>`, `/terminal <anything>`, and `/close` taking nothing after it; v2 is unchanged from base.
- h8: main. Window commands table rows for `/new`, `/terminal`, `/close`, `/close all`.
- h9: main. The child-label wording is a superset (model and effort per harness).
- h10: main. Credits: "Progress is the answer" and "Back across every session on the account".
- h11: main. hold_on_enter paragraphs (blank line between held messages); v2's line is a subset.
- h12: main. The new "Quoting and copying an image" section; the following v2 lines are unchanged.

### docs/secrets.md
- h1: both merged. Main's new "Starting a fleet job with a vault secret" section first (it continues the vault-jobs text above it), then v2's "Server-brokered service credentials" section. They do not overlap.

### docs/setup.md
- h1: both merged. Main's "In nexus 1 a sandboxed AI still runs as the person's Unix login ...", without main's trailing "an own Unix user per AI comes in nexus 2", because v2's following "In nexus 2" paragraph (kept whole) says it in full.
- h2: main. Setup writes `primary-admin` to the drivers file, `--sandboxed`, `check-ais`, and how to change it for the primary conversation. v2's text was base's "setup does not yet mark the installing AI admin", which is now false for v1.
- Flag (outside the conflict, inherited from main): the "About you" bullet still says "setup takes no option for it, and you apply the answer once nexus runs". That contradicts h2's `--sandboxed`. Main left it stale; it should say to pass `--sandboxed` when the person chooses sandboxed. Not changed here.

### Port candidates: v1 behaviour kept from main, no matching code found in v2's app/ core/ scripts/ (grep)
- primary-admin: the drivers-file line, setup `--sandboxed`, `check-ais` "primary conversation" line, and `isAdmin` covering the primary conversation (setup.md, driver-protocol.md `start`).
- Fleet vault job: a `vault-jobs/.../<job>.json` with `"fleet": true` run through `nexus_ssh` `vaultJob`/`secret`, with the private-pipe handoff and `fleet-jobs/` records (secrets.md).
- Locked usage card: "Usage x% used" / "Weekly"/"Fable" lines, and a `/usage` with no reading answered when the lookup ends or after 20 s (accounts.md).
- Return summary: "why your last turn ended"; declarations named once with the mark kept in the store; "other conversations not working now" (coming-back.md).
- nexus_ssh job sweep: at turn start and end and every 10 min while held, at most 32 jobs and one try per machine; release of jobs whose wrapper died (coming-back.md).
- Friend-note kind split: `turn-ended`, `session-broke`, `off-duty`, `stopped` (the person's stop), the store carry-over `nexus:notify-carried`, `human` removed, and the flap line ("went offline and came back N times"). v2's `app/bus/presence.cpp` still uses the old `Stopped` meaning.
- `who`: the `stopped` state, `@primary`, per-session child lines with `(N running)` and one unlabelled line, `session` lines per open tab, and `status` setting taking and text in one call.
- Child agents: label caps of 1024, `programLabel` for background programs, Muse model/effort per sub-agent, Muse `target_missing` disown, Antigravity stall (`child_stall_ms`, 15 min), and the Grok `nexus_child_batch` ledger with restore across driver restarts.
- Wake display summary: 16 results of 400 chars, wording from `wake.json`.
- Credits: progress mid-turn clears out-of-credits (`Supervisor::progressed`), and credits coming back clear across every session on the account (`creditsAvailable`/`clearAccountCredits`).
- Git hosts: git-connect's closed host list (git-mas), `credentials` op `git` with `refused-host`, and `github_git` with `host`/`remote`. v2 `app/edges` has a GitEngine host policy; check it against main's closed-list semantics.
- Window: `tab_move_bias`, `/account` Command-Shift-Enter, `/stop all`, `/new <name>`, `/terminal`, `/close` taking no words, `/close all` (archive all but one), hold_on_enter paragraph joining, and the Copy Image menu with long-press `image_long_press_ms` (v2 has a 1098 image-quote test, but no long-press or Copy Image key found).
- Test hygiene: `NEXUS_SILENT=1` on all non-personal window runs, and the `refuseWithoutTestDisplay` / `NEXUS_TEST_DISPLAY` guard with its scan (AGENTS.md). Nothing like it exists for v2's app/window tests.
- Already in v2 app, no port needed: max_subagents default 1024 with the Muse 64 clamp (`app/drivers`), SessionMeter, and ended-work notices.

## Second merge: current v2

After the first merge (`6afcc425c`), `origin/v2` moved to `15dd8d9fb` (#2060, the sprint-essence and team-works areas; the #1301 row fix). It was merged into the branch:
- `docs/roadmap.sexp` merged cleanly.
- `docs/ROADMAP.md` was rendered again from the merged sexp with `nova-roadmap render`.
- `check` says up to date. The sprint-essence and team-works areas, and the `v2-v1-stop-clears-harness-later` row (done), are present.

## Fixes after the merge

- **`app/cutover/cutover_e2e.cpp:452` (app-cutover, both Linux legs, run 49559779782).** `cutover_t1` failed with `CUTOVER FAIL [app/cutover/cutover_e2e.cpp:452]: nexuswire::BuildVersion == 0x6d87aa123df66f34ull`. The same legs pass on v2 `15dd8d9fb` (run 49558688650, jobs 152592107302 and 152592107990), so the sync caused it.
  - Cause: main's #1701 and #1894 edited `schema/Nexus.schema`, so its build version (`sync::kSchemaBuild`, `schema/gen/NexusTable.h`) is `0x44ea9699878371a1` at v1.0.73. The test pinned the 1.0.17-era value.
  - Fix: pin the v1.0.73 value, the wire v1 speaks at the freeze point. The test is unchanged otherwise and stays mock-only; the real cutover stays disabled.
  - Check: `cutover_t1` passes, and the suite passes 7/7 on hetzner2 (gcc).
- **`.github/workflows/ci.yml`:** the roadmap job's comment now describes the drift check.

## Build and test

Built on hetzner2 (`/srv/v2sync`; every build in an `mr31-build` slot; clang 21.1.8, cmake 4.2.3, Rust 1.98.1, cargo offline against the fleet's warmed registry). Nothing was built on the Studio. The tree is the merge `6afcc425c`, plus `2542e007` for the cutover. `e7a726da` changed only docs, CI and PORTS. Tests ran as the non-root user `rowan`; under root, three core tests refuse to run (`lock_test.cpp:99`, `geteuid() != 0`).

| Suite | Command (as its CI runs it) | Result |
|---|---|---|
| core | `cmake -S core -B b/core -G Ninja -DCMAKE_BUILD_TYPE=Release`; build; `ctest -LE '^nightly$'` | pass, 46/46 |
| app | `cmake -S app -B b/app ...`; build; `ctest -LE '^nightly$'` | build pass; 24/25. `app_broker_test` SEGFAULT (for Emma, below) |
| game | `cmake -S scripts -B b/scripts ...`; build; `ctest -LE '^nightly$'` | pass, 4/4 |
| v2 unified (v2-unified.yml linux) | `cmake -S . -B b/unified`; build of the workflow's target list; its `ctest -R` set | pass, 23/23 |
| app-cutover (gcc) | `cmake -S app/cutover -DNEXUS_CUTOVER_TESTS=ON -DNEXUS_STARLARK_CARGO_OFFLINE=ON`; build; `ctest -LE '^nightly$'` | pass, 7/7 (after the fix above) |
| legacy linux-pr (ci.yml linux config) | `cmake -S . -DNEXUS_V1_LEGACY=ON -DNEXUS_WINDOW=OFF -DNEXUS_WINDOW_LOGIC=ON -DNEXUS_LINK=ON -DNEXUS_SANDBOX_TOOLS=OFF -DNEXUS_OWN_OPTIMIZATION=-O0`; full build; `ctest -L '^unit$'` | build pass; 507/508 as `rowan`. `policy_unit_native` is environmental: its cargo is the CI runner's toolchain, not executable by `rowan` (`permission denied`). It passes as root. |
| legacy linux-window (ci.yml linux-window config) | `... -DNEXUS_WINDOW=ON ...`; full build; `ctest -L '^unit$'` | build pass; 551/552 as `rowan` (the same `policy_unit_native` environment case, which passes as root) |
| stock_window_unit (#2062) | linux-window build; `ctest -R '^stock_window_unit$'` | **pass**. Policy heap counted: client rules 341,920 to 347,144 bytes, server rules 314,304, against the 2,097,152-byte limit. The sync fixes the #2062 failure through main's #946: each policy compiles on a thread of its own, so the limit counts only that policy's memory. |

CI on draft PR #2067 (for CI only, not to be merged): see the PR's checks. The app-cutover Linux legs failed at `6afcc425c`/`e7a726da` and are fixed at `2542e007`.

## For Emma: the app workflow (F0.3)

- **`app_broker_test` fails as a non-root user, and it fails on v2 itself.**
  - On hetzner2 as `rowan` (login shell), v2 `15dd8d9fb`'s own `app/` build fails the same way (rc 139); as root it passes. So the failure is not from the sync, which changes nothing under `app/` except `app/cutover/cutover_e2e.cpp:452`.
  - Symptom: `app/tests/broker_test.cpp:414 FAILED: !is_err` (the mas-bandwidth `nexus_github` call errs), then `:416`, `:417 runner.specs.size() == 1`.
  - The segfault: line 418 reads `runner.specs[0]` with `specs` empty. The test should stop after a failed size check.
  - The error path probably depends on the user's environment (`gh` or the home directory).
- I made no other change to the app workflow.

## For Stella: roster

There are no collisions. Main has no change under `app/`, so `app/engine`'s roster and identity code is v2's, untouched. The v1-side roster behaviour main added (`@primary`, `primary-admin`, the `stopped` state, setup `--sandboxed`, `isAdmin` covering the primary conversation) is in `PORTS.md` as port items for the roster work.
