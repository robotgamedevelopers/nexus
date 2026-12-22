# 05 — Migration, cutover, upgrade, and formal models (nexus v2 at e78f32ba9)

Reviewer 5 of 7. Checkout: a detached worktree (origin/v2, PR #2136). Read-only: no build, test or TLC run. v1 formats were read from `origin/main` (v1.0.80) with `git show`. All paths below are relative to the checkout unless marked `origin/main:`.

## 1. Summary

- v2 cannot import the person's current v1 data. Even the read-only dry run refuses a real v1 server directory: v1 keeps a symlink (`current`) and a `house/` directory there. Data the in-place cutover does write goes to store record kinds the v2 runtime never reads. No side-by-side import command exists.
- The dangerous in-place `HandoverEngine` cutover is compiled out by default (`NEXUS_ENABLE_CUTOVER=OFF`). The fixes in #1412, #1417, #1419, #1423 and #1433 are in the tree (cfde3ea19), so H3, H4, N1 and C5 are fixed. C2, C3, C4, H1 and H2 are still open. C1 is open in a new form: the cutover overwrites the core's record with made-up build IDs. `rollback_to_v1` is not behind the guard. v2 runs as a LaunchAgent, so it does not start before login.
- Each v2 layer (core, app, scripts) has TLA+ models with code trace checks. Only core's checks run on a schedule. The app/ and scripts/ checks, including V1ToV2Handover, run only when someone starts the nightly by hand on v2. The 121 top-level `models/` modules check v1 code, not v2. These v2 state machines have no model or no trace: bus delivery leases, driver stop and restart, the prompt outbox and composer queue, and the engine's turn orchestration.

## 2. Migration findings, by severity

Decisions I made as I went:
- I treated "current v1" as `origin/main` v1.0.80.
- I treated a store record kind that only `app/migration` mentions as "not read by v2" (exact-string search of `app/` and `core/`, excluding tests).
- I did not look at the person's live `~/.nexus`.

### Critical

**M1. The importer refuses any installed v1 server directory.**
- Code: `capture_v1_manifest` walks the whole v1 server directory (`app/migration/v1_parsers.cpp:2079`). It refuses any symlink (`v1_parsers.cpp:2007-2008`) and any file over 64 MiB (`v1_parsers.cpp:1848-1850`), and it reads every file whole.
- v1 always makes `<server dir>/current` a symlink (`origin/main:src/server/builds.cpp:1070-1096`, "The stable link <server dir>/current -> builds/active/current").
- `load_v1_world` ends with this walk (`v1_parsers.cpp:2474-2475`), so `dry_run` and `execute_cutover` both fail.
- Failure: `nexus-engine cutover --dry-run` on the Mac returns "refusing symlink inside persistent tree: …/.nexus/server/current".
- Fix: hash only the paths the importer reads, record symlinks by lstat, and hash files as streams.

**M2. v1's `house/` is a directory, and the importer reads it as a file.**
- Code: `v1_parsers.cpp:2261-2263` reads `<server>/house` with `read_text_nofollow`. That opens it, sees it is not a regular file and refuses (`v1_parsers.cpp:1844-1846`).
- v1 keeps rough edges and asked rounds as files under `<server dir>/house/` (`origin/main:src/server/house.h:11`, `server.cpp:816`, `house.cpp:368`). It has done so since v1.0.39 or earlier.
- The rehearsal fixture writes `house` as a file (`app/migration/tests/v1_to_v2_handover_rehearsal_test.cpp:218`), so tests pass.
- Failure: any server that has had an asked round or rough edge cannot be imported. (UNVERIFIED that the directory exists on his Mac; I did not look.)
- Fix: parse `house/<file>` records.

**M3. Migrated data lands in record kinds v2 never reads (C4, broader than the roadmap says).**
- The cutover writes these store kinds:
  - sessions: `session` (`app/migration/handover.cpp:545`)
  - bus, board, timers, duty and held mail, all in one record: `bus.engine/state` (`handover.cpp:623`)
  - also `ledger.own`, `account.credits`, `account`/`ai`, `client.composer`, `client.kept_draft`, `server.config`, `server.drivers`, `house.record` and `sync.applied`
- The v2 runtime reads other names:
  - roster: the JSON files `<state>/nexus-config/accounts.json` and `ais.json` (`app/engine/engine.cpp:777-778`), which the cutover never writes
  - bus: `bus_state/primary`, then `bus.msg`, `bus.wake`, `bus.board` and `bus.meta` (`engine.cpp:919, 965`)
  - sessions: `session_transcript`, `session_cursor` and `session_prompt_queue` (`app/sync/session_cursor.h:25-29`, `app/sync/prompt_outbox.h:27-30`)
  - credits: `credits_book` (`app/drivers/credits.h:25`)
  - own-work ledger: `jobs_owned` (`app/engine/jobs_store.cpp:17-21`)
- Only `client.ui_layer`, `client.ui_history` (`app/engine/ui_layer_store.h:13-15`) and `bus.board_attachment` (`app/broker/board_bus_host.h:33`) match.
- Failure: after a cutover, v2 starts with no AIs, no transcripts, no board, no timers and no credits holds. The attachments are orphaned.
- Fix: import through v2's own writers (BusEngine per-record, `session_transcript`, `credits_book`, `jobs_owned`), copy `nexus-config/*.json`, and add a cutover-then-engine-open test.

**M4. The 12-15 side-by-side plan has no import path.**
- The only import that writes to disk is inside `execute_cutover`. That is the in-place flip, and it is compiled out (`handover.cpp:1408-1411`).
- `dry_run` writes only to MemFs (`handover.cpp:1243-1297`).
- `execute_cutover` overwrites v1's own unit files in place (`handover.cpp:1689-1691`).
  - The core plist, with Label `nexus-core`, is written to v1's `nexus-server.plist` path.
  - The client plist reuses v1's label `com.robotgamedevelopers.nexus-client` (`handover.cpp:159-184`).
- The v2 desktop does default to its own `~/.nexus-v2` and refuses state under `~/.nexus` (`app/engine/macos_client_main.mm:371-391`). But nothing imports into that directory, and no shadow-run mode exists.
- Fix: add a read-only `nexus-engine import --v1-server-dir … --state-dir ~/.nexus-v2` that writes v2-native records and touches no unit. Make the flip a separate login-item swap.

### High

**M5. C1 is still open in a new form: the cutover replaces the installed core's record with made-up build IDs.**
- Code: `handover.cpp:1527-1537` deletes `record.slot.a/b` and writes `last_good = v1_build_id` and `probation = v2_build_id`. These default to `"1039000000000001"` and `"2000000000000002"` (`handover.h:171-172`). The CLI has no flag to change them (`app/engine/engine_main.cpp:100-120`).
- The supervisor checks `last_good` against `apps/<id>` (`core/supervisor/supervisor.cpp:137-145, 174`), and neither made-up ID is placed there.
- Failure: the swapped unit boots `nexus-core`, which goes straight to rescue.
- Fix: read the installed build ID from `<v2_root>/core` (what `place-app` recorded) and never delete its record.

**M6. C3 is open: the cutover commits before v2 has run.**
- Code: `ctrl.activate_v2` runs `launchctl bootstrap`. Then, in the same call, `commit_probation` runs and the marker is set to `committed` (`handover.cpp:1694-1710`).
- The "health probe" is a separate in-process engine in a temporary directory that counts Starlark modules (`engine.cpp:5338-5360`). It is not the booted v2.
- Fix: commit only after the supervisor reports the v2 pair passed its probation (heartbeat plus a real turn).

**M7. C2 is open in a changed form: the login item ignores the migrated state.**
- Code: the plist runs `Nexus window <v2_root>` (`handover.cpp:175-180`). The app ignores unknown positional arguments (`macos_client_main.mm:485-512`) and uses `~/.nexus-v2` (`macos_client_main.mm:371`).
- Failure: the window opens on different state from the migrated root, unless the root happens to be `~/.nexus-v2`. (UNVERIFIED that a window appears; I did not run it.)
- Fix: emit `--state-dir <root>` and test the plist against the real app.

**M8. The CLI cannot configure the cutover for the real install.**
- Code: `v2_boot_executable` defaults to `/usr/local/bin/nexus-core` (`handover.h:169`), but v2 installs boot at `<root>/boot` (`core/supervisor/cli.cpp:330-333`). `v2_window_executable`, the build IDs and `now_ms` have no flags either (`engine_main.cpp:100-120`).
- Failure: the boot-target check (`handover.cpp:186-191`) refuses. If the defaults happen to exist, the wrong binaries are booted.
- Fix: derive all of these from the installed `<v2_root>/core`.

**M9. Every transcript entry loses its time (`at_ms`).**
- v1 since aa0bcece4 writes `at_ms` as the last field of each entry's tail (`origin/main:src/store/store.cpp:23-55, 84`).
- `V1Entry` has no `at_ms` field (`app/migration/v1_types.h:179-197`), and the decoder never reads it (`v1_parsers.cpp:206-225`).
- Failure: the import passes, but /merge ordering and entry times are lost.
- Fix: read the trailing u64 for kinds 0-3 and 5.

**M10. Whole kinds of v1 data are never read.** These are: `vault/`, `harness/<provider>/<account>` (vendor homes holding logins and CLI transcripts), `reserve/`, `policy.bundle.json` (server and client), `<server>/cairn`, `tool-grants`, `bus-filtered/`, `services.json` and `fleet-config`. `load_v1_world` reads only the paths at `v1_parsers.cpp:2212-2475`. See the table in section 3.
- v2 also reads some v1 files in place instead of importing them: `tool-grants` (`app/broker/registry_tool.h:49-55`) and AI memory under `~/.nexus/server/ais/<AI>/memory` (`app/drivers/wall_spec.cpp:138, 437`). Two live servers would then share them.
- Fix: list every v1 path and decide import, share or drop for each.

**M11. H2 is open, and a re-run after a rollback deletes v2's data.**
- `perform_rollback_internal` restores the unit files and the marker. It never carries what v2 did back to v1 (`handover.cpp:1299-1385`).
- A later re-run (allowed when the marker says `rolled_back`) runs `remove_all` on `<v2_root>/store`, `vault` and `blobs` (`handover.cpp:1520-1523`).
- Fix: export v2 writes on rollback, or move the old v2 state aside instead of deleting it.

**M12. H1 is open: `recover_interrupted` has no caller** outside tests (`handover.cpp:1728`; grep of `app/` and `core/`). A crash mid-cutover leaves the marker at `staged` or `probation`, and nothing runs at boot to recover it.

### Medium

**M13. `rollback_to_v1` is outside the compile guard.**
- `execute_cutover` and `recover_interrupted` refuse when the cutover is not built (`handover.cpp:1411, 1729`), but `rollback_to_v1` does not (`handover.cpp:1760-1776`).
- It is reachable as `nexus-engine cutover --rollback` (`engine_main.cpp:295-302`).
- With any `cutover.marker` that says `staged`, `probation` or `committed` under the given `--v2-root-dir`, it rewrites live unit files from backups. It also runs real `launchctl bootout …/nexus-core` and `bootstrap` (`handover.cpp:868-884`). A stray rehearsal tree is enough to trigger it.
- Fix: guard it too.

**M14. The migration clock is still a constant (fable M30).**
- Code: `now_ms = 1'796'600'000'000` (about 2026-12-07) at `v1_parsers.h:74`. The fixes in 795026a5a and 56cc969c4 (#1407) are not in the tree; I checked with `git merge-base`.
- Effects:
  - The credits filter keeps holds that have already reset (`v1_parsers.cpp:2259, 1527`).
  - The probation deadline is written in the past (`handover.cpp:1535-1537`).
  - Migrated bus messages are stamped with this time (`handover.cpp:336-337`).
- Fix: default to the wall clock.

**M15. Test fault switches live in production code, and the trace does not watch the real import.**
- `HandoverOptions::trace_bug = PromoteUnhealthy` makes `execute_cutover` commit an unhealthy v2 and return OK (`handover.h:177`, `handover.cpp:1619-1631`).
- The `import_domain` trace events come from a loop that only inserts six names (`handover.cpp:1570-1577`). The real import is one later call (`handover.cpp:1580-1590`).
- So the V1ToV2Handover trace check cannot see a real partial import.
- Fix: move faults behind a test-only seam, and emit events from the staging code.

**M16. `accounts.json` `max_concurrent_turns` is silently dropped.** v1 added the key in e0891e700 (`origin/main:src/accounts/registry.cpp:707`). The v2 parser ignores keys it does not know (`app/migration/v1_json.cpp:546-574`). Fix: carry it, or refuse unknown keys.

**M17. The server does not start before login.**
- macOS: the v2 core unit is a LaunchAgent at `~/Library/LaunchAgents/com.robotgamedevelopers.nexus-core.plist` (`core/supervisor/cli.cpp:392`, `core/boot/boot.cpp:366`), loaded in the `gui/<uid>` domain (`handover.cpp:859-866`).
- Linux: a `systemd --user` unit with `WantedBy=default.target` (`boot.cpp:368`). No linger is set up in v2 code.
- This is the same as v1. Fix, if wanted: a LaunchDaemon with `UserName`, and linger on Linux.

### Low

- **L1. The roadmap is stale.** `docs/roadmap.sexp:387-396` says #1412, #1417, #1419, #1423 and #1433 are "Awaiting integration", but cfde3ea19 (in the tree) integrated them.
- **L2. The refusal message lists findings that are already fixed** ("a re-run destroys the only v1 backup", `handover.cpp:1397-1403`).
- **L3. Dry-run cannot run beside a live v1 (UNVERIFIED).** It refuses with Busy while v1 holds its store lock exclusively (`v1_parsers.cpp:1966-1971`). I did not check whether v1 holds that lock exclusively while it runs.

### Status of the cutover findings

| Finding | Status | Evidence |
|---|---|---|
| C1: unit boots a deleted core | Partly fixed; open in a new form | Core dir kept, boot target checked (`handover.cpp:1497-1503, 1524-1528`); record replaced with made-up IDs (M5) |
| C2: login item opens no window | Open (changed) | M7 |
| C3: commits without v2 having run | Open | M6 |
| C4: v2 never reads migrated bus state | Open, broader | M3 |
| C5: re-run destroys the only v1 backup | Fixed | Re-run refused unless the marker says `rolled_back` (`handover.cpp:1421-1440`); backups written once (`handover.cpp:1542-1557`). Residue: M11 |
| H1: `recover_interrupted` has no caller | Open | M12 |
| H2: rollback drops what v2 did | Open | M11 |
| H3: abort reports RolledBackToV1 with v1 stopped | Fixed | `abort_pre` forces `restore_v1` (`handover.cpp:1470-1480, 1354-1356`) |
| H4: rolled_back marked before the restore | Fixed | Marker written only after the restore succeeds; `staged` allowed (`handover.cpp:1358-1362, 1761-1765`) |
| N1: empty health_probe commits | Fixed | `handover.cpp:1442-1448` |

The guard itself:
- `option(NEXUS_ENABLE_CUTOVER … OFF)` (`app/migration/CMakeLists.txt:23, 88-90`).
- `nexus_app_migration_cutover_on` is built with the cutover on, but it is EXCLUDE_FROM_ALL and linked only by `v1_to_v2_handover_rehearsal_test` and `app_migration_walk` (`app/migration/tests/CMakeLists.txt:7, 48`).
- No workflow or script sets the option ON (grep of `.github`, `scripts`, `tools`).

The supervisor's own swap, probation, rollback and last-good path (`core/supervisor/supervisor.cpp:101-272`) is modelled and trace-checked nightly (section 4). The cutover never reaches it (M5, M6). One note: a probation cut short by a restart is cleared, not shunned (`supervisor.cpp:131-136`). That is by design.

## 3. Data coverage (v1.0.80 data vs the v2 importer)

"Read" means `load_v1_world` parses it. "Used" means the v2 runtime reads what the cutover writes. All rows are subject to M1 and M2, which stop the whole import before any of it is used.

| v1 data | Imported? | Notes |
|---|---|---|
| Session store `store/snapshot` + `store/log` (fmt 4/3, tags A1-AE) | Read, not used | Formats match v1.0.80. `at_ms` dropped (M9). Written as `session`, which v2 does not read (M3) |
| Transcripts in vendor CLI homes `harness/<provider>/<account>` | Not imported | No reference in `app/migration`. v2 uses `<state>/accounts/<acct>` (`engine.cpp:744`) |
| `ais/<ai>/memory` | Hashes only | SHA-256 list in `ai.memory` (`handover.cpp:594-603`). Files left in place; v2 drivers read v1's directory in place (`wall_spec.cpp:138`) |
| Cairns (`<home>/<ai>/cairns` or ais.json `cairns`) | Hashes only | `ai.cairn` (`handover.cpp:605-614`) |
| Server cairn store `<server>/cairn` | Not imported | — |
| Bus history (transcript kind-5 entries) | Read, not used | Part of sessions |
| Held mail and receipts (`nexus:held`, `nexus:mail`, `nexus:bus:in` keys) | Read, not used | Into `bus.engine`, `bus.receipt` (M3) |
| `bus-filtered/` envelopes | Not imported | — |
| Board notes `notes/notes` | Read, not used | Into `bus.engine` (M3) |
| Board attachments `notes/files/<id>/*` | Imported and used | `bus.board_attachment` + blobs. Orphaned, because the notes themselves are unread |
| Timers and wakes (in `notes/notes`, v1/v2 header) | Read, not used | Into `bus.engine` |
| Own-work ledger (`nexus:own` keys) | Read, not used | `ledger.own`; v2 uses `jobs_owned` |
| Duty (`nexus:duty` keys) | Read, not used | `bus.duty` / `bus.engine` |
| Credits book `<server>/credits` | Read, not used | Format matches. Constant clock (M14). v2 reads `credits_book` |
| `accounts/<acct>/<file>` tokens | Imported to A3 vault | `stage_secrets_into_a3_vault`. Whether v2 reads `<root>/vault` is UNVERIFIED |
| `nexus-config/accounts.json` | Read, not used | v1-3 accepted; `max_concurrent_turns` dropped (M16). v2 reads the JSON file, which the cutover does not copy |
| `nexus-config/ais.json` | Read, not used | Keys match v1.0.80. Same problem as accounts.json |
| `nexus-config/credentials.json` | Read, not used | `policy.credentials` |
| v1 vault `<server>/vault` | Not imported | — |
| `policy.bundle.json` (server and client) | Not imported | — |
| `ui-layer.json` + history | Imported and used | Kinds and record layout match `ui_layer_store.h`. Used only if the window opens the same store (M7) |
| `reserve/` | Not imported | — |
| `house/` (rough edges, asked rounds) | Breaks the import | M2 |
| `tool-grants` | Not imported | v2 reads v1's file in place |
| `config`, `drivers` | Read, not used | — |
| Client kept drafts, composers, tab and prefs files | Read, not used | No v2 reader of `client.*` except ui_layer |
| `sprint/state.json` | Read; use UNVERIFIED | — |
| `services.json`, `fleet-config`, `terminals` book, `harness-updates` | Not imported | — |
| LaunchAgent plists | Backed up, then overwritten in place | M4 |

## 4. Models

How to read this table:
- "Trace" means a code walk produces a trace and TLC checks it against the model (`*Trace.tla` with a walk).
- "CI" is what actually runs. Key facts:
  - Scheduled runs use only the default branch's workflow files. Main's `nightly.yml` has one v2 job, `core-models-v2`, which checks out `v2` (`origin/main:.github/workflows/nightly.yml:164-205`).
  - v2's own `v2-models` job (`.github/workflows/nightly.yml:107-158`) turns on every `*_MODELS` option. Its own comment says it runs by dispatch until v2 is the default branch (`nightly.yml:104-106`).
  - No pull request runs TLC. `app-migration.yml:63, 100` sets `APP_MIGRATION_MODELS=OFF`.
- I did not query GitHub for past dispatch runs (UNVERIFIED how often anyone starts them).

| Model | Code it covers | Trace? | Trace checked in CI? | Where |
|---|---|---|---|---|
| CoreBoot, CoreConnection, CoreDurable, CoreHeld, CoreInterface, CoreLinkEpoch (+CoreLinkLayout), CoreLock, CoreReap, CoreRecord, CoreSupervisor, RescueView, WindowPresenter | `core/` L1-L9 | Yes (12 trace modules, `core/models/CMakeLists.txt`) | **Yes, nightly** | main `nightly.yml` `core-models-v2`, ref v2 |
| CoreSystem | Composition of the core layers | No (model + 9 witnesses) | Model only, nightly | Same job |
| AppRuntime, AppBroker | `app/` A1 host, A7 broker | Yes (`app/models/CMakeLists.txt:46-68`) | No: dispatch only | v2 `nightly.yml` `v2-models` |
| AppBus | `app/bus` BusEngine | Yes (`app/bus/models/CMakeLists.txt:45-51`) | No: dispatch only | v2-models |
| RepeatWakes (v1 module, reused) | `app/bus` timers | Yes (`app/bus/models/CMakeLists.txt:57-67`) | No: dispatch only | v2-models |
| AppStopHold | `app/common/stop_rule.h` | **No trace** (model + 1 witness, `app/bus/models/CMakeLists.txt:54-55`) | Model only, dispatch | v2-models |
| AppDrivers | `app/drivers/sessions` SessionManager | Yes, but the walk never calls `stop_open_turn`, `stop_and_clear_queue` or `end_stop_by_person` (`app/drivers/tests/drivers_walk.cpp`; `sessions.h:241-253`) | No: dispatch only | v2-models |
| GrokChildBatch | `app/drivers/grok_batch` | Yes | No: dispatch only | v2-models |
| AppEdges | `app/edges` | Yes (`app/edges/CMakeLists.txt:163-167`) | No: dispatch only | v2-models |
| AppEdgesPushGuard (layout model) | push-guard object-store layout | No (layout model, 5 reversed witnesses) | **Yes, every PR and push** | `app-edges.yml:138-150` |
| EngineGrant | `app/engine` grant check | Yes (`app/CMakeLists.txt:517`) | **Yes, on push to v2/main (not PRs)** | `v2-unified.yml:82-95` |
| AppJobs | `app/jobs` | Yes (`app/jobs/CMakeLists.txt:144-148`) | No: dispatch only | v2-models |
| (none) | engine jobs integration | A walk writes `AppJobsTraceData` but **no TLC checks it** (`app/CMakeLists.txt:594-607`, label unit) | No | — |
| V1ToV2Handover | `app/migration` HandoverEngine | Yes, but weakly bound (M15) | No: dispatch only | v2-models |
| AppStarlark | `app/starlark` | Yes | No: dispatch only | v2-models |
| AppStore | `app/store` | Yes | No: dispatch only | v2-models |
| AppSync, AppSyncCursor | `app/sync` | Yes (`app/sync/models/CMakeLists.txt:90-101`) | No: dispatch only | v2-models |
| GameUiSurface | `app/ui_kit` | Yes | No: dispatch only | v2-models |
| AppUsers | `app/users` | Yes | No: dispatch only | v2-models |
| AppVault | `app/vault` | Yes | No: dispatch only | v2-models |
| AppWall | `app/wall` | Yes | No: dispatch only | v2-models |
| AppClientLock, AppWindowHandover | `app/window` | Yes | No: dispatch only | v2-models |
| GameFleet, GamePolicyBus, GameSprint, SprintDashboard, GameViewsReload | `scripts/` Starlark | Yes | No: dispatch only | v2-models |
| watch: AccountSwitch, Relay, VoiceTurn | `watch/` (v1-tree build, not in the v2 build) | Yes (`watch/tests/CMakeLists.txt:69-82`) | Yes, nightly, but against main's v1 tree | main `models.yml` shard `watch-app` |
| `models/`: 115 modules (105 with a trace) + handover, placement, rollback, store, supervision, takeover | **v1 code only** (`src/`; no walk in `tests/model` includes `app/` or `core/`) | Yes for v1 | Yes, nightly, on main with `NEXUS_V1_LEGACY=ON` (`models.yml:93`) | main `models.yml` |

Important v2 state machines with no model, or no trace check:
- **Engine turn orchestration** (`app/engine/engine.cpp`: driver turns, bus injection into turns, stop): no model. AppDrivers covers the driver's own turn queue only, and its walk never exercises stop.
- **Bus delivery leases** (`pending_lease_ms`, `app/bus/bus.h:25`; review finding state.md H3, double delivery after 10 minutes): no model. AppBus has no lease.
- **Stop and restart:** AppStopHold is a model only, with no trace. The driver stop calls are untraced. /restart has no v2 model.
- **Composer and prompt queue:** `app/sync/prompt_outbox` (`session_prompt_queue`) and `app/engine/composer_checkpoint.h` have no model. AppSync's "outbox" is the link reply queue, not this one.
- **Sync:** modelled and traced (AppSync, AppSyncCursor). The only gap is that it runs on dispatch only.
- **The v2 window shell's tabs, selection and composer:** no v2 model. v1's `Window.tla` binds v1's `src/model.h`, which v2 does not build.

Index arithmetic: I found two v2 layout models.
- CoreLinkLayout: the trace uses its operators, and `WLinkEpochWrap` is the reversed witness (`core/models/CMakeLists.txt:136`).
- AppEdgesPushGuard.
- UNVERIFIED whether the store's file framing (`app/store` SNA2/TXB2) or core's record slots have a byte-layout model with a reversed witness. AppStore and CoreRecord are state-machine models.
