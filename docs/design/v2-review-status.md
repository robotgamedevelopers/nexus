# nexus v2 Review Status (Marked Against `origin/v2` `2e7726a47`)

- **Review baseline:** `75c01df9` (2026-12-07/08 — 8 Opus slice reviews, 4 Fable cold verifications with 123 checked / 0 refuted, 1 independent Fable whole-repo review) plus the 2026-12-10 exit-redaction audit (`exit-redaction` C1–C2).
- **Audited against:** `origin/v2` at `2e7726a4791badb3752ee070b214c7e8ee9b05d9` (2026-12-11, after PR #1337 roadmap reconcile and PR #1334 wall follow-ups).
- **Merged since `4b784ea4`:** `#1151` (core daemon), `#1152` (core/link epochs & random 0600 key), `#1228` (cutover default-OFF refuse guard), `#1230` (boot SIGTERM/SIGINT reap), `#1231` (`cutover_e2e` lock drain), `#1235` (core model bindings), `#1237` (refuse silent v1 fallback), `#1238` (one durable state store), `#1239` (L5 held processes), `#1240`, `#1244` (vendor provenance), `#1245`–`#1251` (vault crash durability, driver TLA+ binding, Starlark safety), `#1253`–`#1256` (Seatbelt injection, redactor 512 B, vault rekey intent, TXB2 torn tail), `#1258`–`#1267` (store compaction, Starlark bounds, exit-redaction 2a–2d, drivers SIGPIPE, jobs persistence), `#1269`–`#1270` (drivers execvp/env, production wall), `#1273` (per-record bus), `#1276`, `#1278`–`#1279`, `#1281`–`#1282`, `#1284`, `#1287`–`#1288`, `#1294` (line-budget gates retired), `#1304` (corrupt session quarantine), `#1325`, `#1334`, `#1337`.
- **Open fix PRs cross-checked (not yet merged on `origin/v2`):** `#1229` (Windows kept-dir CI guard), `#1268` (exit-redaction 2e audit/forge), `#1274` (`drivers.md` C2 `host_has_grant`), `#1275` (`state.md` C3 production bus delivery), `#1277` (`drivers.md` H1 `sign_in_held`), `#1280` (`drivers.md` H3 16 MiB stdin), `#1285` (`fable-whole.md` H14 push guard), `#1286` (`fable-whole.md` H9 `/tmp` defaults), `#1289` (`drivers.md` H5 Claude subagents), `#1290` (`broker` H8 OpenSSH flags), `#1303` (`sync` H1+H2), `#1306` (`app/embed`), `#1327` (`-everywhere` strict gate).
- **Already-tracked slices cross-referenced below:**
  - **Cutover (`window-cutover.md` C1–C5, H1–H6, H-W1–H-W14):** Marked separately by Johnny; PR `#1228` (`871bf8772`) turns the board warning into a default-OFF compile-time refusal guard (`-DNEXUS_ENABLE_CUTOVER=OFF`). Cutover is out of scope for Patrick L1–L6; underlying cutover defects remain **OPEN** until cutover is scheduled.
  - **Admin AI credentials (`security.md` H5) and line-budget gates (`build-ci-provenance.md` H4/H5, `fable-whole.md` H25/H26, `core.md` M17, `whole.md` M1, `drivers.md` L3):** **`CLOSED (BY DESIGN)`** per Glenn's rulings (`#1145`, `#1294`).

## Summary Counts by Layer & Status

| Layer | Total | OPEN (C / H) | OPEN | PARTLY FIXED | FIXED | CLOSED (BY DESIGN) |
|---|---:|---:|---:|---:|---:|---:|
| 0. Build/CI/Provenance | 43 | 0C / 1H | 20 | 1 | 15 | 7 |
| 1. Core | 78 | 1C / 7H | 48 | 1 | 29 | 0 |
| 2. App Foundation | 70 | 1C / 4H | 50 | 4 | 15 | 1 |
| 3. App Services | 99 | 4C / 32H | 83 | 2 | 14 | 0 |
| 4. App UI & Cutover | 4 | 0C / 2H | 3 | 1 | 0 | 0 |
| 5. Game & Sprint | 21 | 2C / 5H | 20 | 1 | 0 | 0 |
| 6. Whole-System / Fable | 11 | 1C / 2H | 9 | 1 | 1 | 0 |
| **Total** | **326** | **9C / 53H** | **233** | **11** | **74** | **8** |

## Master Review Table (Bottom-Up by Layer, Then Severity C → H → M → L)

| Layer | Source & ID | Severity | Finding | Status | PR / Evidence (file:line) |
|---|---|:---:|---|---|---|
| 0. Build/CI/Provenance | `build-ci-provenance.md` C1 | C | No app or game TLA+ model, witness or trace check runs in any CI. | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155` runs `v2-models` with every `*_MODELS=ON` guard; `app/CMakeLists.txt:17`, `app/bus/CMakeLists.txt:15`, `app/drivers/CMakeLists.txt:17` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` C2 | C | Core's trace checks have never run in CI, and the nightly is wedged. | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155`, `core/models/CMakeLists.txt:42,115,122`; `.github/workflows/core.yml:20-23`, `.github/workflows/nightly.yml:30-32` |
| 0. Build/CI/Provenance | `fable-whole.md` C11 | C | No TLA+ model runs in this tree's CI. | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155` (`v2-models`); `app/CMakeLists.txt:22-23`, `docs/design/nexus-2-layers.md:5` |
| 0. Build/CI/Provenance | `state.md` C2 | C | No TLA+ model or trace check in app/ or scripts/ runs in any CI. | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155` (`v2-models` turns on every `*_MODELS` option); `app/store/CMakeLists.txt:19`, `app/bus/CMakeLists.txt:15`, `app/sync/CMakeLists.txt:17` |
| 0. Build/CI/Provenance | `whole.md` C6 | C | No v2 TLA+ model or trace check runs in CI | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155` (`v2-models`); `core/CMakeLists.txt:33`, `.github/workflows/app-store.yml:45`, `.github/workflows/app-starlark.yml:59` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H1 | H | Per-commit CI is structurally red, and it reports timeouts as failures. | FIXED | PR #1148 (`4b1ad090`): `.github/everywhere.py:1-105` names timeouts, `.github/v2-build-env.sh:1` warm builds; Windows kept-dir hardening in PR #1229; `.github/workflows/core.yml:136-141`, `.github/core-build.sh:50`, `.github/workflows/app-bus.yml:41` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H2 | H | `ui_kit_bench` gates every commit on wall-clock time, and it is red on Windows every time. | FIXED | PR #1148 (`4b1ad090`): `app/ui_kit/tests/CMakeLists.txt:18` moves `ui_kit_bench` to `LABELS "perf;nightly"`; `app/ui_kit/tests/CMakeLists.txt:15`, `app/ui_kit/tests/ui_kit_bench.cpp:177-186`, `app/ui_kit/tests/ui_kit_bench.cpp:32-60` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H3 | H | `linux-window` and `linux-window-program` never get a runner, so every `ci` run hangs as queued. | FIXED | `.github/workflows/ci.yml:510-511` runs on `[self-hosted, Linux, X64, nexus-build]` (passing on PR #1232/#1233); `.github/workflows/ci.yml:511` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H4 | H | Core meets its 12k budget by packing code, not by being 12k lines of normally written code. | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H5 | H | The app "5,000-line budget" counts 2 of 17 layers. About 66k app lines have no budget check. | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates (after #1243/#1283) |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H6 | H | Core does not compile for iOS at the reviewed commit. | FIXED | PR #1148 (`988ca792`): `core/window/apple.mm:99-103,254-258` guards IOSurface cache under `#if !TARGET_OS_IPHONE`; `core/window/apple.mm:255`, `.github/workflows/core.yml:9` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` H7 | H | The top-level build silently falls back to v1, and drops app and game, on some OSes. | FIXED | PR #1237 (`bdb5ca9cb`): top-level CMake refuses silent v1 fallback and silent app/scripts drop |
| 0. Build/CI/Provenance | `drivers.md` H8 | H | The TLA+ binding is not real: models never run in CI, the trace checks a re-written spec, and the invariants can't fail. | FIXED | PR #1148 (`4b1ad090`) CI model wiring + PR #1246 (`527fb89ec`) binds AppDriversTrace via INSTANCE AppDrivers |
| 0. Build/CI/Provenance | `fable-whole.md` H24 | H | Migration crash recovery and fencing exist only in tests. | OPEN | `app/migration/handover.cpp:1259-1336` |
| 0. Build/CI/Provenance | `fable-whole.md` H25 | H | The app line budget passes by a counter bug and covers 2 of 17 directories. | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates (after #1243/#1283) |
| 0. Build/CI/Provenance | `fable-whole.md` H26 | H | Core's 12,000 budget is met by packing statements onto lines. CONFIRMED (run) [slice; I saw the packing] | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates (after #1241) |
| 0. Build/CI/Provenance | `game.md` H1 | H | The TLA+ models (AppStarlark, Game S2+S4, GameSprint, GameFleet, views) run in no CI, nightly included. | FIXED | PR #1148 (`4b1ad090`): `.github/workflows/nightly.yml:107-155` (`v2-models`, dup of `state.md C2`); `.github/workflows/app-starlark.yml:59`, `.github/workflows/nightly.yml:46`, `CMakeLists.txt:7` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M1 | M | `core/gen` reproduces, but nothing keeps it reproducible. | OPEN | `cmake/schema.cmake:20`, `cmake/schema.cmake:96`, `.github/workflows/ci.yml:706-726` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M2 | M | Generated code is 10 times the core budget, and some of it is dead. | OPEN | `core/CMakeLists.txt:174` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M3 | M | Game-layer traces bind the Starlark to stand-in hosts, not the product host. | OPEN | `scripts/sprint/models/CMakeLists.txt:24-41` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M4 | M | The game and app trace harnesses are weaker than core's, and their timeouts are hard-coded. | OPEN | `scripts/sprint/cmake/sprint_trace.cmake:22-50`, `core/cmake/tlc.cmake:66-74` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M5 | M | Test and build parallelism break the stated rules. | PARTLY FIXED | PR #1148 (`4b1ad090`) added warm dirs & nightly tier; PR #1229 hardens Windows kept-dir concurrency; `.github/workflows/core.yml:57`, `.github/workflows/core.yml:131` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M6 | M | The merge commit has no green CI. | FIXED | PR #1148 (`4b1ad090`) restored honest CI on `v2`; Windows runner lock guard in PR #1229; `.github/workflows/ci.yml:1`, `.github/everywhere.py:1` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M7 | M | `dlopen` and `LoadLibrary` get around the dependency check. | OPEN | `core/window/linux.cpp:1`, `core/platform/posix.cpp:1276`, `core/platform/win32.cpp:592` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` M8 | M | The link and OCB depart from the decided design: hand-written, not mosh vendored. | OPEN | `docs/design/nexus-2.md:174-200`, `core/tests/crypto_test.cpp:1-2` |
| 0. Build/CI/Provenance | `core.md` M16 | M | The 118k lines of generated parsers are never regenerated in CI. | OPEN | `.github/workflows/ci.yml:720` |
| 0. Build/CI/Provenance | `core.md` M17 | M | The 12k line budget is met by packing lines. | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates |
| 0. Build/CI/Provenance | `fable-whole.md` M28 | M | Rust tree: 182-184 crates per host, five hosts, nothing vendored. | OPEN | `app/starlark/rust/Cargo.lock:1`, `scripts/views/rust/Cargo.lock:1` |
| 0. Build/CI/Provenance | `whole.md` M1 | M | The line budgets are met by packing statements onto one line, and they exclude most of the code | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates |
| 0. Build/CI/Provenance | `whole.md` M11 | M | The Starlark host pulls in 182 crates, built `--offline` without vendoring | OPEN | `.github/workflows/v2-unified.yml` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L1 | L | PQClean's recorded SHA-256 is malformed, and nothing verifies VENDOR.txt. | FIXED | PR #1244 (`0077511b3`): CI verifies vendor provenance and fixes PQClean VENDOR.txt |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L2 | L | The rescue font has no pin, and some of our own code sits under `vendor/`. | FIXED | PR #1244 (`0077511b3`): CI verifies vendor provenance and fixes rescue_font VENDOR.txt |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L3 | L | Vendored metadata is local, though the code is not. | OPEN | `core/vendor/monocypher/README.md`, `core/vendor/pqclean/README.md`, `core/vendor/pqclean/LICENSE.txt` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L4 | L | Two different line counters, and a copy-paste header. | OPEN | `app/cmake/app_size.cmake`, `core/cmake/core_size.cmake` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L5 | L | Core's `install` ships a test stub as `lib/nexus/application`. | OPEN | `core/CMakeLists.txt:300-316`, `core/supervisor/store.cpp:157-163` |
| 0. Build/CI/Provenance | `build-ci-provenance.md` L6 | L | Per-commit functional tests depend on real time and real UDP. | OPEN | `core/tests/chaos_network_test.cpp` |
| 0. Build/CI/Provenance | `core.md` L8 | L | Vendor provenance. | OPEN | `core/vendor/bearssl/VENDOR.txt` |
| 0. Build/CI/Provenance | `core.md` L9 | L | One TLC message check depends on the jar version. | OPEN | `core/cmake/tlc.cmake:92` |
| 0. Build/CI/Provenance | `drivers.md` L3 | L | The app line budget doesn't cover drivers or engine. | CLOSED (BY DESIGN) | PR #1294 (`e41e23725`) removed all line-budget and packing-ratchet gates |
| 0. Build/CI/Provenance | `drivers.md` L4 | L | Unit tests use real processes, the filesystem and sockets. | OPEN | `app/drivers/tests/drivers_test.cpp:742`, `app/tests/runtime_test.cpp:126`, `app/tests/broker_test.cpp:461` |
| 0. Build/CI/Provenance | `fable-whole.md` L4 | L | Seat private keys are plaintext base64 at 0600 beside the ciphertext; envelope has no rollback pin (`app/vault/src/vault_format.cpp:323-342`). | OPEN | `app/vault/src/vault_format.cpp:323-342` |
| 0. Build/CI/Provenance | `fable-whole.md` L12 | L | `core/vendor/pqclean/VENDOR.txt` gives a 63-hex-digit SHA-256; the generator for `core/gen` is not in the tree and nothing regenerates and compares. | OPEN | `core/vendor/pqclean/VENDOR.txt` |
| 0. Build/CI/Provenance | `fable-whole.md` L13 | L | `app_host_check_bad_major` uses `WILL_FAIL`, so a crash also passes (`app/tests/CMakeLists.txt:63`). | OPEN | `app/tests/CMakeLists.txt:63` |
| 1. Core | `core.md` C1 | C | The core daemon exits instead of showing rescue, and that gets good core builds refused for good. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:216`, `core/boot/boot.cpp:241-248`, `core/supervisor/supervisor.cpp:108-111` |
| 1. Core | `core.md` C2 | C | The rescue view has no terminal behind it. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:240-242`, `core/rescue/render.cpp:126`, `docs/design/nexus-2.md:58` |
| 1. Core | `fable-whole.md` C1 | C | A bad application build makes core exit in a loop: no rescue, no fallback to the known-good build. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:211-221`, `core/supervisor/supervisor.cpp:132-135` |
| 1. Core | `fable-whole.md` C2 | C | A bad application permanently refuses a good new core; fixing the application does not recover. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:218-232`, `core/boot/boot.cpp:268-291`, `core/boot/boot.cpp:136` |
| 1. Core | `fable-whole.md` C3 | C | The shipped engine cannot stay up under the shipped core daemon. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:44-160`, `app/engine/engine.cpp:1497-1504`, `core/interface/interface.h:129` |
| 1. Core | `fable-whole.md` C4 | C | The swap / check / probation / rollback state machine has no production caller. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.cpp:154`, `app/cutover/cutover_e2e.cpp:1472`, `core/supervisor/cli.cpp:340-352` |
| 1. Core | `fable-whole.md` C5 | C | The link is not in core; the application owns the connection. | OPEN | `app/engine/engine.cpp:1593-1623`, `core/supervisor/cli_main.cpp:55-63`, `docs/design/nexus-2.md:176-199` |
| 1. Core | `fable-whole.md` C6 | C | The rescue view has no shell, and the recovery verbs do not reach a running daemon. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:241-243`, `core/rescue/render.cpp:126`, `core/supervisor/cli.cpp:108-190` |
| 1. Core | `whole.md` C1 | C | The production daemon kills every healthy application and shuns it within ~15 s | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:114-119`, `core/supervisor/cli_main.cpp:44-161`, `core/supervisor/supervisor.cpp:427-429` |
| 1. Core | `whole.md` C2 | C | There is no production swap path; `place-app --activate` bypasses check and probation | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:197-256`, `core/supervisor/cli.cpp:337-350`, `core/supervisor/cli.cpp:216-235` |
| 1. Core | `whole.md` C3 | C | `core run` exits with status 1 instead of staying in rescue | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:217-229`, `core/boot/boot.cpp:259-308`, `core/boot/boot.cpp:338-351` |
| 1. Core | `core.md` H1 | H | An unreadable record has no recovery path; a torn first slot write is enough. | FIXED | PR #1151 (`8995092cd`, merged); `core/record/record.cpp:187-196`, `core/supervisor/cli.cpp:35-38`, `core/record/record.cpp:261` |
| 1. Core | `core.md` H2 | H | Ballast is regrown at every start, so a full disk stops core from starting. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:208`, `core/record/record.cpp:471-473`, `core/platform/posix.cpp:276-290` |
| 1. Core | `core.md` H3 | H | The production app peer makes up health events. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:51`, `core/interface/interface.h:25-27`, `core/supervisor/supervisor.cpp:230` |
| 1. Core | `core.md` H4 | H | The production peer always reports a pair alive and drops resource limits. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.h:68-78`, `core/supervisor/cli_main.cpp:44-166`, `core/supervisor/supervisor.h:142` |
| 1. Core | `core.md` H5 | H | A transient save failure at promotion kills core. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.cpp:395-399`, `core/rescue/render.cpp:362`, `core/supervisor/cli_main.cpp:239` |
| 1. Core | `core.md` H6 | H | The held-process layer is not wired into the production daemon. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/store.cpp:142-151`, `core/supervisor/cli_main.cpp:138-157` |
| 1. Core | `core.md` H7 | H | A link peer restarting under the same key wedges the session, and its channels stall. | FIXED | PR #1152 (`rowan/v2-core-link`); `core/link/session.cpp:162`, `core/link/socket.cpp:35-38`, `core/tests/link_test.cpp:699` |
| 1. Core | `core.md` H8 | H | The link's only live users run on a fixed, public key, so nonces repeat and packets can be forged. | FIXED | PR #1152 (`rowan/v2-core-link`); `core/link/link.h:119`, `core/link/session.cpp:44-45`, `app/engine/engine_main.cpp:32-36` |
| 1. Core | `core.md` H9 | H | Raising core's interface minor version breaks every installed app. | OPEN | `core/interface/interface.cpp:497` |
| 1. Core | `core.md` H10 | H | On Linux the window never appears and takes no input; a broken app can crash core with SIGBUS | OPEN | `core/window/linux.cpp:200-204`, `core/window/linux.cpp:106-125` |
| 1. Core | `core.md` H11 | H | Several trace bindings to the TLA+ models are hollow (Glenn's rule) | PARTLY FIXED | Link replay (`core/models/CoreConnectionTrace.tla:1`, `core/models/CMakeLists.txt:122`) & RescueView seeds (`core/models/RescueView.tla:1`) fixed in PR #1148; `CoreSystem.tla` trace & planted-fault witnesses remain OPEN (daemon traces expanded in PR #1151); `core/record/record.cpp:260`, `core/tests/link_walk.cpp:225`, `core/models/CoreConnectionTrace.tla:47` |
| 1. Core | `core.md` H12 | H | A single start failure of last_good goes straight to rescue, without a retry or a step back. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.cpp:133-135`, `core/supervisor/cli_main.cpp:66` |
| 1. Core | `core.md` H13 | H | Windows handle passing can close a handle inside an unrelated process. | OPEN | `core/platform/win32.cpp:1299-1307` |
| 1. Core | `fable-whole.md` H1 | H | Engine state defaults to `/tmp/nexus-engine-l6-<pid>`. | OPEN | `app/engine/engine.cpp:1470-1476`, `core/supervisor/cli_main.cpp:181` |
| 1. Core | `fable-whole.md` H2 | H | The production peer fabricates the check evidence. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:38-40` |
| 1. Core | `fable-whole.md` H3 | H | Core's error paths lie about why the application died. | OPEN | `core/supervisor/cli_main.cpp:147` |
| 1. Core | `security.md` H1 | H | OCB nonce reuse across sessions under the same key, and the boot-epoch scheme wraps. | FIXED | PR #1152 (`rowan/v2-core-link`); `core/link/session.cpp:44-45`, `app/engine/engine.cpp:1619-1623`, `core/link/session.cpp:29-38` |
| 1. Core | `whole.md` H1 | H | Under core, every app start gets a fresh, empty store in `/tmp/nexus-engine-l6-<pid>` — CONFIRMED by reading | OPEN | `app/engine/engine.cpp:1469-1474`, `core/supervisor/cli_main.cpp:183` |
| 1. Core | `whole.md` H6 | H | Held processes cannot be used in production, so AI work does not survive a swap | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:130-150`, `core/supervisor/store.cpp:131`, `core/supervisor/store.cpp:146-150` |
| 1. Core | `whole.md` H8 | H | The app-signing trust root is trust-on-first-use from a CLI argument | OPEN | `core/supervisor/cli.cpp:186-192`, `core/supervisor/cli.cpp:195-196`, `core/supervisor/cli.cpp:219` |
| 1. Core | `whole.md` H9 | H | CLI recovery verbs are overwritten by the running daemon, and the rescue phase never acts on them | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.cpp:37-43`, `core/supervisor/cli.cpp:91-165`, `core/supervisor/supervisor.cpp:318` |
| 1. Core | `whole.md` H10 | H | Hello and self-check are invented by the core; the candidate gate checks nothing the app says | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:84-86`, `core/supervisor/cli_main.cpp:87-91`, `core/supervisor/supervisor.cpp:238-243` |
| 1. Core | `core.md` M1 | M | Record lock is non-blocking everywhere. | OPEN | `core/record/record.cpp:242`, `core/platform/posix.cpp:468-491`, `core/platform/posix.cpp:440` |
| 1. Core | `core.md` M2 | M | The supervisor rereads 6 MiB of record every frame. | OPEN | `core/supervisor/supervisor.cpp:286`, `core/record/record.cpp:116-124`, `core/platform/posix.cpp:185-203` |
| 1. Core | `core.md` M3 | M | A record that validates can still be too big for its slot. | OPEN | `core/record/record.cpp:221-225`, `core/supervisor/supervisor.cpp:277` |
| 1. Core | `core.md` M4 | M | App GC can delete a placed build before it is recorded. | OPEN | `core/supervisor/store.cpp:308-350` |
| 1. Core | `core.md` M5 | M | Signature trust is first-use, and `min_minor` is neither hashed nor signed. | OPEN | `core/supervisor/cli.cpp:188-193`, `core/supervisor/store.cpp:39-42` |
| 1. Core | `core.md` M6 | M | Held processes from a crashed core are marked lost and never killed. | OPEN | `core/held/held.cpp:138-144` |
| 1. Core | `core.md` M7 | M | `Process::drop` (POSIX) gives up after about 300 ms and leaves a zombie. | OPEN | `core/platform/posix.cpp:773-780`, `core/platform/platform.h:147-148` |
| 1. Core | `core.md` M8 | M | `remove_tree` checks with `lstat` and then `opendir`s by path. | OPEN | `core/platform/posix.cpp:244-249`, `core/platform/win32.cpp:452-461`, `core/supervisor/store.cpp:322` |
| 1. Core | `core.md` M9 | M | `has_open_path_under` fails open. | OPEN | `core/platform/posix.cpp:379-380`, `core/platform/win32.cpp:604`, `core/held/held.cpp:428` |
| 1. Core | `core.md` M10 | M | A build can end up both good and refused. | OPEN | `core/boot/boot.cpp:243-247` |
| 1. Core | `core.md` M11 | M | Rescue typing is doubled or garbled on macOS and Windows. | OPEN | `core/rescue/render.cpp:296-310`, `core/window/apple.mm:207-216`, `core/platform/win32.cpp:222` |
| 1. Core | `core.md` M12 | M | The rescue chord is matched differently in different places. | OPEN | `core/window/presenter.cpp:57-68`, `core/interface/interface.cpp:337`, `core/rescue/render.cpp:285` |
| 1. Core | `core.md` M13 | M | The window layer and rescue session can disagree about leaving rescue. | OPEN | `core/window/presenter.cpp:497-506`, `core/rescue/render.cpp:377-378`, `core/supervisor/cli_main.cpp:241` |
| 1. Core | `core.md` M14 | M | Rescue input path loses or delays input. | OPEN | `core/rescue/render.cpp:203-227`, `core/supervisor/cli_main.cpp:240-242`, `core/window/presenter.cpp:460-463` |
| 1. Core | `core.md` M15 | M | A stalled app freezes core's main loop. | OPEN | `core/interface/interface.cpp:292-301`, `core/supervisor/cli_main.cpp:66`, `core/supervisor/cli_main.cpp:162` |
| 1. Core | `core.md` M18 | M | "Post-quantum" holds for signatures only. | OPEN | `docs/design/nexus-2.md:178` |
| 1. Core | `fable-whole.md` M1 | M | Torn first record write bricks the root. | FIXED | PR #1151 (`8995092cd`, merged); `core/record/record.cpp:178-190` |
| 1. Core | `fable-whole.md` M2 | M | Any `step_frame`/input error exits core. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/cli_main.cpp:239-242` |
| 1. Core | `fable-whole.md` M3 | M | Unreadable record → core exits, not rescue. | FIXED | PR #1151 (`8995092cd`, merged); `core/supervisor/supervisor.cpp:108-111`, `core/supervisor/cli_main.cpp:210` |
| 1. Core | `fable-whole.md` M4 | M | Link: a peer restarting with the same key can be dropped as replay forever. | FIXED | PR #1152 (`rowan/v2-core-link`); `core/link/session.cpp:29-37`, `app/engine/engine.cpp:1619-1623` |
| 1. Core | `fable-whole.md` M5 | M | Link: after a peer restart, surviving local channels keep their old offsets. | FIXED | PR #1152 (`rowan/v2-core-link`); `core/link/session.cpp:208-210` |
| 1. Core | `fable-whole.md` M6 | M | Signing seeds on the command line; trust on first use. | OPEN | `core/supervisor/cli.cpp:192-216` |
| 1. Core | `fable-whole.md` M8 | M | Candidate start blocks the daemon thread. | OPEN | `core/supervisor/cli_main.cpp:65-72` |
| 1. Core | `fable-whole.md` M10 | M | Fault-injection branches compiled into production. | OPEN | `core/supervisor/supervisor.cpp:483`, `core/crypto/pq_sign.cpp:363-381` |
| 1. Core | `whole.md` M6 | M | Application errors are swallowed, and exits are misreported | OPEN | `core/supervisor/cli_main.cpp:186-187`, `core/supervisor/cli_main.cpp:137` |
| 1. Core | `whole.md` M7 | M | Core's frame loop blocks while the app starts | OPEN | `core/supervisor/cli_main.cpp:56-81` |
| 1. Core | `whole.md` M9 | M | The supervisor reads the record from disk every frame — CONFIRMED by reading | OPEN | `core/supervisor/supervisor.cpp:286`, `core/supervisor/supervisor.cpp:38`, `core/rescue/render.cpp:362` |
| 1. Core | `whole.md` M12 | M | Handover drains only the window side — CONFIRMED by reading | OPEN | `core/supervisor/cli_main.cpp:101-112` |
| 1. Core | `core.md` L1 | L | Silent no-ops on some platforms. | OPEN | `core/platform/posix.cpp:609`, `core/platform/win32.cpp:875` |
| 1. Core | `core.md` L2 | L | Comments and test labels that don't match the code. | OPEN | `core/boot/boot.h:9`, `core/boot/boot.cpp:78-81` |
| 1. Core | `core.md` L3 | L | Fault-injection switches compiled into production code. | OPEN | `core/supervisor/supervisor.h:180`, `core/supervisor/supervisor.cpp:483`, `core/window/window.h:132` |
| 1. Core | `core.md` L4 | L | Smaller record-store losses. | OPEN | `core/supervisor/store.cpp:64`, `core/supervisor/store.cpp:57`, `core/supervisor/cli.cpp:116` |
| 1. Core | `core.md` L5 | L | Verify-then-open races. | OPEN | `core/supervisor/cli_main.cpp:172-178`, `core/platform/posix.cpp:944` |
| 1. Core | `core.md` L6 | L | VT parser issues. | OPEN | `core/rescue/vt.cpp:159`, `core/rescue/grid.cpp:88-94`, `core/rescue/grid.cpp:152` |
| 1. Core | `core.md` L7 | L | Small link issues. | OPEN | `core/link/session.cpp:192`, `core/link/socket.cpp:361-372` |
| 1. Core | `core.md` L10 | L | Reinstalling a build clears its `tried` mark even mid-first-start. | OPEN | `core/boot/boot.cpp:158` |
| 1. Core | `fable-whole.md` L1 | L | `start_pair` returns ok with no pair when the library file is missing (`core/supervisor/cli_main.cpp:50`); the supervisor then waits out the 30 s check... | OPEN | `core/supervisor/cli_main.cpp:50` |
| 1. Core | `fable-whole.md` L2 | L | `boot verb` ignores the `service.lock` result (`core/boot/boot.cpp:336`); `boot.lock` still serialises. | OPEN | `core/boot/boot.cpp:336` |
| 1. Core | `fable-whole.md` L3 | L | `FileRecordStore::save` rebuilds `BuildInfo` with the current interface version rather than the build's (`core/supervisor/store.cpp:57-58`). | OPEN | `core/supervisor/store.cpp:57-58` |
| 1. Core | `fable-whole.md` L14 | L | Comments the code does not back: `app/broker/json.h:19` (UTF-8 rejected), "256-bit AEAD" list containing `aes256-ctr` (`core/link/link.h:22`, `app/broke... | OPEN | `app/broker/json.h:19`, `core/link/link.h:22` |
| 1. Core | `security.md` L1 | L | The `ssh -G` PQ check is circular. | OPEN | `core/link/bootstrap.cpp:180-200`, `core/link/link.h:21` |
| 1. Core | `security.md` L2 | L | The trusted-keys trust anchor sits in the same root as the packages it verifies. | OPEN | `core/crypto/pq_sign.cpp:300-308`, `core/supervisor/store.cpp:53` |
| 1. Core | `security.md` L5 | L | Test fault seams are compiled into the production RNG path. | OPEN | `core/crypto/pq_sign.cpp:363-381` |
| 1. Core | `whole.md` L1 | L | `core status` reports the phase from the record, not from anything running | OPEN | `core/supervisor/cli.cpp:52` |
| 1. Core | `whole.md` L4 | L | The core/app ABI struct is defined twice, with no shared header or static check, and the manifest is never read | OPEN | `core/supervisor/cli_main.cpp:20-28`, `app/runtime/abi.h:49-56` |
| 2. App Foundation | `fable-whole.md` C12 | C | The job "wall" fails open and the one program runner can hang the engine. | FIXED | PR #1249 (`d42618502`): jobs/edges fail closed without WallEnforcer and bound runner drain + deadline |
| 2. App Foundation | `fable-whole.md` C13 | C | First-boot vault crash leaves the engine permanently unopenable. | FIXED | PR #1245 (`408f57615`): app/vault writes seat key and initial vault durably before committing registry |
| 2. App Foundation | `game.md` C1 | C | A script can abort the host with a stack overflow, at compile time or at runtime. | FIXED | PR #1250 (`e4b71ba8c`): app/starlark guards compile-time AST nesting and json recursion against stack overflow |
| 2. App Foundation | `game.md` C2 | C | The heap limit is not a limit: one builtin can overshoot it 50x, and a large multiply aborts the process. | FIXED | PR #1251 (`1dd62f288`): app/starlark enforces heap limit before sequence multiply and per statement |
| 2. App Foundation | `game.md` C3 | C | A broken script bricks the engine at startup, and live edits are never picked up. | PARTLY FIXED | PR #1247 (`c225a8733`) merged for startup/reload harness; live reload in running server binary tracked under Patrick L3(c) |
| 2. App Foundation | `game.md` C4 | C | In production, every builtin the engine doesn't answer falls back to an empty per-call mock that defaults to success. | FIXED | PR #1248 (`48bcb1824`): app/starlark fails closed on unhandled live host capabilities |
| 2. App Foundation | `whole.md` C4 | C | The Starlark host silently uses an in-memory mock for every capability the engine doesn't implement; gates pass by default and merges are made up | OPEN | `app/starlark/rust/src/game_builtins.rs:194-211`, `app/starlark/rust/src/lib.rs:450-453`, `app/engine/engine.cpp:658-905` |
| 2. App Foundation | `fable-whole.md` H4 | H | Store refuses to open after a torn tail whose payload contains a valid batch frame. | FIXED | PR #1256 (`d1660a930`): app/store ignores embedded TXB2 frames inside torn tail payload |
| 2. App Foundation | `fable-whole.md` H5 | H | Store history poisons the store. | FIXED | PR #1258 (`eece2563a`): app/store bounds history bytes and stops failed compaction from poisoning store |
| 2. App Foundation | `fable-whole.md` H11 | H | Wall escape by Seatbelt profile injection through `argv[0]`. | FIXED | PR #1253 (`90bc2ff29`): wall refuses macOS Seatbelt SBPL profile injection in argv[0] and interpolated paths |
| 2. App Foundation | `fable-whole.md` H22 | H | Most Starlark capabilities silently run on a per-call mock and report success. | OPEN | `app/engine/engine.cpp:659-906`, `app/starlark/rust/src/game_builtins.rs:194-210` |
| 2. App Foundation | `fable-whole.md` H27 | H | Several trace specs do not bind model to code. | OPEN | `app/starlark/tests/starlark_walk.cpp:232-246`, `scripts/runner/src/lib.rs:423-432`, `app/jobs/tests/jobs_walk.cpp:390-392` |
| 2. App Foundation | `game.md` H2 | H | The custom dispatcher bypasses the capability policy, and `store_get` reroutes by substring. | FIXED | PR #1264 (`a7303e648`): app/starlark enforces CapabilitySet policy before custom_dispatcher_ |
| 2. App Foundation | `game.md` H3 | H | Most of the A13 capability surface is unwired in production. | OPEN | `scripts/tools/cairn.star:31-33`, `app/starlark/rust/src/lib.rs:1310-1322` |
| 2. App Foundation | `game.md` H4 | H | The live capability host grows without bound. CONFIRMED that it grows; the rate is | FIXED | PR #1259 (`fbd1d1b24`): app/starlark bounds CapabilityHost audits, traces, jobs, and secret handles |
| 2. App Foundation | `security.md` H2 | H | macOS Seatbelt profile injection through argv[0], a full wall escape. CONFIRMED by trace; latent (app/users only). | FIXED | PR #1253 (`90bc2ff29`): wall refuses macOS Seatbelt SBPL profile injection in argv[0] and interpolated paths |
| 2. App Foundation | `security.md` H5 | H | The admin seat runs as the owner, the same uid as the server. | CLOSED (BY DESIGN) | Glenn ruling 2026-12-07 (`SUMMARY.md`, PR #1145 `de936ab7`): admin AI runs with human user's credentials by design; `app/users/policy.cpp:258-276`, `app/broker/policy.cpp:36-41`, `app/wall/policy.cpp:1352-1360` |
| 2. App Foundation | `security.md` H13 | H | No v2 TLA+ model or trace check runs in CI, and several trace walks cannot fail. | PARTLY FIXED | CI model wiring fixed in PR #1148 (`.github/workflows/nightly.yml:107-155`); hollow trace walks in security/app layers remain OPEN; `app/wall/CMakeLists.txt:16`, `app/users/CMakeLists.txt:16`, `app/CMakeLists.txt:17` |
| 2. App Foundation | `security.md` H14 | H | The streaming redactor leaks structural tokens longer than 512 characters across chunk boundaries. CONFIRMED. (sub-review) | FIXED | PR #1254 (`71b230ee3`): vault streaming redactor prevents structural token leaks past 512 B |
| 2. App Foundation | `security.md` H15 | H | A rekey or mint that fails after its intent file is written, followed by later writes, loses secrets on the next restart. CONFIRMED. (sub-review) | FIXED | PR #1255 (`f854316e0`): vault cleans up failed rekey/mint intent and guards writes against pending intents |
| 2. App Foundation | `state.md` H5 | H | All jobs state is in memory in production, while the model and trace assume it survives restarts. | FIXED | PR #1267 (`b5b2f9747`): engine/jobs persists all A6 jobs state in A2 Store + FileAuditSink across restarts |
| 2. App Foundation | `whole.md` H4 | H | Live Starlark editing is not wired, and a Starlark error takes the whole app down | OPEN | `app/starlark/starlark.cpp:877`, `app/engine/engine.cpp:611-615` |
| 2. App Foundation | `fable-whole.md` M12 | M | Linux `net_allow` opens the port to every host. | OPEN | `app/wall/policy.cpp:1379` |
| 2. App Foundation | `fable-whole.md` M13 | M | Wall refuses the harness read grants its own floor allows. | OPEN | `app/wall/policy.cpp:1133-1140`, `app/wall/policy.cpp:1394` |
| 2. App Foundation | `fable-whole.md` M14 | M | Privilege-drop design contradicts its sudoers. | OPEN | `app/users/policy.cpp:413-440`, `app/users/backend.cpp:541-556` |
| 2. App Foundation | `fable-whole.md` M21 | M | Bench worker scores a timeout as `fail`. | OPEN | `app/edges/bench_worker.cpp:187-189`, `app/starlark/starlark.cpp:849` |
| 2. App Foundation | `fable-whole.md` M23 | M | Housekeeping classifies by `CMakeCache.txt` before git and deletes after 24 h quiet. | OPEN | `app/jobs/housekeep.cpp:703-706` |
| 2. App Foundation | `fable-whole.md` M29 | M | Store open trusts un-synced bytes; new store directory's parent not fsynced. | OPEN | `app/store/journal.cpp` |
| 2. App Foundation | `game.md` M1 | M | The game clock wraps and truncates. | OPEN | `app/engine/engine.cpp:892`, `app/starlark/rust/src/game_builtins.rs:741-751` |
| 2. App Foundation | `game.md` M2 | M | `load_game_tree` loads a partial tree, or none, from stray files. | OPEN | `app/starlark/starlark.cpp:818-823` |
| 2. App Foundation | `game.md` M3 | M | The schema check skips modules by name. | OPEN | `app/starlark/rust/src/lib.rs:1294`, `app/starlark/rust/src/lib.rs:1073-1081` |
| 2. App Foundation | `game.md` M10 | M | The deadline doesn't cover host calls. | OPEN | `app/starlark/rust/src/lib.rs:242-278` |
| 2. App Foundation | `security.md` M1 | M | The Linux wall grants read access to all of `/proc`. | OPEN | `app/wall/policy.cpp:1332-1336` |
| 2. App Foundation | `security.md` M3 | M | `run_walled` allocates on the heap in the forked child on macOS. CONFIRMED code; deadlock | OPEN | `app/wall/wall.cpp:75-97`, `app/wall/wall.cpp:298` |
| 2. App Foundation | `security.md` M4 | M | `launch_as` checks one plan and executes another. | OPEN | `app/users/policy.cpp:743`, `app/users/backend.cpp:456` |
| 2. App Foundation | `security.md` M5 | M | `SeatCapabilityGate` resolves principals across names and slugs, which can map a non-admin to the admin. Logic CONFIRMED; latent, since the gate has no... | OPEN | `app/users/policy.cpp:803-818` |
| 2. App Foundation | `security.md` M6 | M | `ensure_user` runs path-based root operations that follow symlinks in parent components. | OPEN | `app/users/backend.cpp:53-74`, `app/broker/policy.cpp:614-621` |
| 2. App Foundation | `security.md` M8 | M | Vault envelopes have no sender authentication and no rollback protection. CONFIRMED. (sub-review) | OPEN | `app/vault/src/vault_format.cpp:647-727`, `app/vault/src/vault_seat.cpp:504-544` |
| 2. App Foundation | `security.md` M9 | M | Held secrets live only in memory. CONFIRMED. (sub-review) | OPEN | `app/vault/include/nexus/vault/vault.h:164` |
| 2. App Foundation | `security.md` M10 | M | Secrets the redactor does not catch. CONFIRMED. (sub-review) | OPEN | `app/vault/src/redactor.cpp:269`, `app/vault/src/crypto_hash.cpp:241` |
| 2. App Foundation | `security.md` M11 | M | The vault registry can lose updates when two `VaultStore` instances share a directory. PLAUSIBLE. (sub-review) | OPEN | `app/vault/src/vault_seat.cpp:177-197`, `app/engine/engine.cpp:520`, `app/migration/handover.cpp:747` |
| 2. App Foundation | `state.md` M1 | M | Store watch batches can arrive out of commit order, and callbacks can run after `unwatch` returns. | OPEN | `app/store/store.cpp:299-303`, `app/sync/server_sync.cpp:21` |
| 2. App Foundation | `state.md` M2 | M | A failed auto-compaction latches the store failed, whatever the cause. | FIXED | PR #1258 (`eece2563a`): app/store stops failed auto-compaction from poisoning store |
| 2. App Foundation | `state.md` M3 | M | Commit failure can coexist with a durable commit. | OPEN | `app/store/journal.cpp:147-157` |
| 2. App Foundation | `state.md` M4 | M | Bit rot in the last batch silently drops acknowledged data. | OPEN | `app/store/journal.cpp:283-325` |
| 2. App Foundation | `state.md` M5 | M | `Store::disk_kinds()` returns a reference to a mutable map without the lock. | OPEN | `app/store/store.cpp:864-866`, `app/sync/server_sync.cpp:37` |
| 2. App Foundation | `state.md` M10 | M | Windows file-system gaps. | OPEN | `app/store/win32_fs.cpp:338-340` |
| 2. App Foundation | `state.md` M11 | M | Memory and disk diverge when a store write fails, and some multi-step writes are not atomic. | OPEN | `app/jobs/reserve.cpp:234-236`, `app/sync/session_cursor.cpp:676-698`, `app/jobs/ledger.cpp:204-213` |
| 2. App Foundation | `whole.md` M2 | M | There is a lot of duplication across layers | OPEN | `scripts/CMakeLists.txt`, `app/starlark/json_lite.h`, `scripts/views/host/json_lite.h` |
| 2. App Foundation | `whole.md` M3 | M | The vault uses hand-rolled PQ and classical crypto (~3k lines) that duplicates core's vendored libraries | OPEN | `app/vault/tests/vault_test.cpp:160-220` |
| 2. App Foundation | `whole.md` M4 | M | The "zero-alloc" claims are unsupported | OPEN | `app/starlark/tests/starlark_hotpath_bench.cpp:70-79` |
| 2. App Foundation | `whole.md` M10 | M | A custom dispatcher bypasses the capability policy — CONFIRMED by reading | OPEN | `app/starlark/starlark.cpp:384-398` |
| 2. App Foundation | `drivers.md` L7 | L | In app/runtime, a rescue chord or an early heartbeat puts the host into a terminal state. | OPEN | `app/runtime/runtime.cpp:282`, `app/runtime/runtime.cpp:333` |
| 2. App Foundation | `fable-whole.md` L5 | L | "Zero heap allocations" in the forked child is false on macOS (`app/wall/wall.cpp:71-97,148`). | OPEN | `app/wall/wall.cpp:71-97` |
| 2. App Foundation | `fable-whole.md` L7 | L | Windows vault files get no ACL (`app/vault/src/fs_durable.cpp:355`). | OPEN | `app/vault/src/fs_durable.cpp:355` |
| 2. App Foundation | `fable-whole.md` L8 | L | No-ssh is partly a path/port blocklist. | OPEN | `app/wall/policy.cpp:640`, `app/wall/policy.cpp:866-871` |
| 2. App Foundation | `fable-whole.md` L10 | L | Capability host `audits_`/`traces_`/`jobs_` grow without bound (`app/starlark/starlark.cpp:356-360`). | OPEN | `app/starlark/starlark.cpp:356-360` |
| 2. App Foundation | `fable-whole.md` L11 | L | Audit: `FileAuditSink` restarts sequence at 1, no fsync, no `O_NOFOLLOW`; the binary uses a memory sink (`app/jobs/audit.cpp:68-83`). | OPEN | `app/jobs/audit.cpp:68-83` |
| 2. App Foundation | `game.md` L2 | L | `print()` writes to the process's stderr without limit | OPEN | `app/starlark/rust/src/lib.rs:774` |
| 2. App Foundation | `game.md` L3 | L | An embedded NUL truncates the UI context. | OPEN | `app/starlark/starlark.cpp:1063` |
| 2. App Foundation | `security.md` L3 | L | The Seatbelt key-file deny is case-sensitive and uppercase. | OPEN | `app/wall/policy.cpp:1765` |
| 2. App Foundation | `security.md` L4 | L | The Linux wall grants write access to `/dev/shm` for every walled AI | OPEN | `app/wall/policy.cpp:1818` |
| 2. App Foundation | `security.md` L9 | L | Vault minor items, all from the sub-review: | OPEN | `app/vault/src/crypto_hash.cpp:427`, `app/vault/src/vault_compat.cpp:325`, `app/vault/src/vault_seat.cpp:1063` |
| 2. App Foundation | `state.md` L1 | L | Memory amplification. | OPEN | `app/store/store.cpp:797-825` |
| 2. App Foundation | `state.md` L5 | L | Parent directory not synced. | OPEN | `app/store/store.cpp:330` |
| 2. App Foundation | `state.md` L6 | L | Predictable lease token. | OPEN | `app/jobs/reserve.cpp:89-100` |
| 2. App Foundation | `state.md` L8 | L | Speculative versions. | OPEN | `app/store/store.cpp:43` |
| 2. App Foundation | `whole.md` L3 | L | The AI roster is hard-coded in C++ | OPEN | `app/users/policy.cpp:203-210` |
| 3. App Services | `drivers.md` C1 | C | The engine's SSP server listens on 0.0.0.0 with a hard-coded public key, and every request runs as "emma" with no authorization: remote control of the h... | PARTLY FIXED | PR #1152 fixes random 0600 link key; hard-coded `"emma"` caller identity remains OPEN; `app/engine/engine_main.cpp:32-35`, `app/engine/engine.cpp:1654`, `app/engine/engine.cpp:1281` |
| 3. App Services | `drivers.md` C2 | C | `host_has_grant` always answers true: fleet and registry authorization is bypassed. | OPEN | `app/engine/engine.cpp:829-833`, `scripts/fleet/orchestrator.star:56-58`, `scripts/fleet/records.star:436` |
| 3. App Services | `drivers.md` C3 | C | Writing to a vendor CLI that has exited kills the whole server with SIGPIPE. | FIXED | PR #1265 (`1cdc9e7e4`): app/drivers+engine ignores SIGPIPE and handles EPIPE cleanly on exited driver stdin |
| 3. App Services | `drivers.md` C4 | C | When `execve` fails, the fallback runs the CLI with the server's full, unscrubbed environment and resolves it on the server's PATH. | FIXED | PR #1269 (`82e23f661`): drivers remove execvp fallback, require absolute binary, and scrub child env |
| 3. App Services | `drivers.md` C5 | C | No sandbox wall is ever applied: `start_driver` never enables one, and `wrap_with_wall` silently returns the bare command. | FIXED | PR #1270 (`c31eff5be`) production PlatformWallEnforcer + Linux nexus-wall-exec + PR #1334 (`5a389513b`) follow-ups |
| 3. App Services | `fable-whole.md` C8 | C | No AI is launched as its own user, inside a wall, or at all. | OPEN | `app/engine/engine.cpp:565`, `app/engine/engine.cpp:537-547`, `app/drivers/process_posix.cpp:171-203` |
| 3. App Services | `security.md` C1 | C | The SSP link key is a public constant by default, the server binds 0.0.0.0, and the only override is a command-line argument. | PARTLY FIXED | PR #1152 replaces hard-coded key with random 0600 key; `0.0.0.0` bind / CLI override review remains; `app/engine/engine_main.cpp:32-36`, `app/engine/engine_main.cpp:163-167`, `app/engine/engine_main.cpp:181` |
| 3. App Services | `security.md` C2 | C | The MCP channel has no caller identity, and `nova.cli.bridge` runs nova-* tools with arguments the caller chooses. | OPEN | `app/engine/engine.cpp:1281`, `app/engine/engine.cpp:939-944`, `app/engine/engine.cpp:950-960` |
| 3. App Services | `state.md` C1 | C | The bus rewrites its whole state as one store record. The store keeps up to 10,000 full copies of it. Once a snapshot passes 2 GiB, compaction is refuse... | FIXED | PR #1273 (`0dee1a863`): per-record bus storage + atomic legacy migration |
| 3. App Services | `state.md` C3 | C | The production engine never delivers bus messages. | OPEN | `app/engine/engine.cpp:575-592`, `app/bus/bus.h:20-25`, `app/engine/engine.cpp:584-589` |
| 3. App Services | `drivers.md` H1 | H | A `NoCredential` error bricks the session permanently: nothing ever clears `sign_in_held`. | OPEN | `app/drivers/sessions.cpp:906`, `app/drivers/sessions.cpp:482` |
| 3. App Services | `drivers.md` H2 | H | A person's prompt is refused whenever `driver_down` is set, and three common events set it. | FIXED | PR #1287 (`cc8f4a128`): person prompt wakes non-held down driver and keeps Done(Error) live |
| 3. App Services | `drivers.md` H3 | H | Any prompt line over 1 MiB, including any pasted image over about 780 KB, leaves a turn open forever with nothing sent. | OPEN | `app/drivers/sessions.cpp:500`, `app/drivers/sessions.cpp:534`, `app/drivers/process_posix.cpp:39` |
| 3. App Services | `drivers.md` H4 | H | Steering a Claude session writes a nexus-protocol message into Claude's stream-json stdin. | FIXED | PR #1279 (`cfaacc6fa`): drivers emit Claude stream-json user message in encode_steer |
| 3. App Services | `drivers.md` H5 | H | Claude subagent accounting regressed from v1: background agents, shells and Monitors stop being counted once they launch. | OPEN | `app/drivers/adapters.cpp:2078-2097`, `drivers/claude/src/driver.ts:2030-2110` |
| 3. App Services | `drivers.md` H6 | H | One oversized or unparseable stdout line drops the rest of the batch, including a `Done`, which leaves the turn stuck open. | FIXED | PR #1278 (`092a6801e`): discard only oversized/unparseable stdout lines without dropping Done |
| 3. App Services | `drivers.md` H7 | H | The fork/exec in `PosixProcessHost::spawn` is unsafe; it should reuse core's `Process::spawn`. CONFIRMED (traced); deadlock | OPEN | `app/drivers/process_posix.cpp:165-203`, `core/platform/posix.cpp:555` |
| 3. App Services | `drivers.md` H9 | H | No supervision: a dead driver is never restarted with backoff, and there is no "starts held". | OPEN | `src/server/drivers.h:166-167`, `src/server/driver_messages.h:30-32`, `app/drivers/sessions.cpp:1035` |
| 3. App Services | `drivers.md` H10 | H | The prompt queue starves and is overtaken after a turn ends in an error. | FIXED | PR #1284 (`eac597f58`): drain prompt queue on non-blocking error and preserve FIFO order |
| 3. App Services | `drivers.md` H11 | H | A `nexus.debug.crash` channel in the production engine handlers calls `std::_Exit(137)`. | FIXED | PR #1276 (`f4c8f7f6a`): removed production nexus.debug.crash _Exit(137) backdoor |
| 3. App Services | `fable-whole.md` H6 | H | Bus state is one blob that only grows. | OPEN | `app/bus/bus.cpp:121-138` |
| 3. App Services | `fable-whole.md` H7 | H | `nexus_ssh copy_to/copy_from` reads and writes any local path as the broker user. | FIXED | PR #1281 (`22b2d27ce`) + PR #1325 (`c4d972685`): confine nexus_ssh copy_to/copy_from local paths to canonical allowed_workspace_roots |
| 3. App Services | `fable-whole.md` H8 | H | Every `nexus_ssh` command line is rejected by OpenSSH; with that fixed it would offer the server user's own keys. CONFIRMED (run) / | OPEN | `app/broker/policy.h:19-20`, `app/broker/ssh_github.cpp:192-199` |
| 3. App Services | `fable-whole.md` H9 | H | `/tmp` defaults give shell as the broker user through `nexus_github`. | OPEN | `app/broker/ssh_github.cpp:212` |
| 3. App Services | `fable-whole.md` H10 | H | The GitHub floor (SEC-02) is bypassable at least six ways. | FIXED | PR #1288 (`310b8045a`): closed SEC-02 GitHub floor bypasses in app/broker |
| 3. App Services | `fable-whole.md` H12 | H | Drivers: a dead or missing CLI kills the server with SIGPIPE; a stalled one freezes it. | OPEN | `app/drivers/process_posix.cpp:40` |
| 3. App Services | `fable-whole.md` H13 | H | The server runs `git` unwalled in AI-writable repos. | OPEN | `app/drivers/memory_loader.cpp:162-223`, `app/edges/git.cpp:251-287` |
| 3. App Services | `fable-whole.md` H14 | H | Push guard bypassable three ways. | OPEN | `app/edges/git.cpp:74-85` |
| 3. App Services | `fable-whole.md` H15 | H | Forge sends the token and performs the mutation before checking TLS. | FIXED | PR #1282 (`94f3e6552`): verify https:// and PQ TLS handshake before sending Forge token or mutation |
| 3. App Services | `fable-whole.md` H16 | H | No credential, TLS or ssh-key path exists outside tests. | OPEN | `app/broker/mcp_server.cpp:31-47`, `app/broker/policy.cpp:516-533` |
| 3. App Services | `fable-whole.md` H17 | H | Secret scan is evadable and quadratic. | OPEN | `app/bus/scanner.cpp:16-36` |
| 3. App Services | `fable-whole.md` H18 | H | Sync cannot survive a swap. | OPEN | `app/sync/server_sync.cpp:255-261` |
| 3. App Services | `fable-whole.md` H19 | H | The five drivers cannot complete a turn against the real CLIs. | OPEN | `app/drivers/sessions.cpp:486-489`, `app/drivers/adapters.cpp:2064-2085` |
| 3. App Services | `fable-whole.md` H20 | H | One undecodable session record stops the engine opening. | FIXED | PR #1304 (`6a800600e`): quarantine corrupt session records on open instead of bricking engine |
| 3. App Services | `security.md` H3 | H | The bridge's `--as` pin can be overridden through the `action` string. Broker logic CONFIRMED; exploit | OPEN | `app/broker/ssh_github.cpp:858` |
| 3. App Services | `security.md` H4 | H | The broker cannot keep credentials from the AI it serves. CONFIRMED (design). (sub-review) | OPEN | `app/broker/policy.cpp:354`, `app/broker/broker_main.cpp:93-94`, `app/broker/policy.cpp:324-339` |
| 3. App Services | `security.md` H6 | H | GitHub repo and domain checks are derived from arguments the attacker controls. CONFIRMED. (sub-review) | OPEN | `app/broker/policy.cpp:620-622` |
| 3. App Services | `security.md` H7 | H | The gh write-verb list misses mutating commands. CONFIRMED. (sub-review) | OPEN | `app/broker/policy.cpp:591-595` |
| 3. App Services | `security.md` H8 | H | The bridge ignores `writes`, and child subagents get every bridged tool. CONFIRMED. (sub-review) | OPEN | `app/broker/policy.cpp:818-826` |
| 3. App Services | `security.md` H9 | H | The broker's gh defaults live in world-writable /tmp paths. Code CONFIRMED; exploit PLAUSIBLE once a runner is wired. (sub-review) | OPEN | `app/broker/ssh_github.cpp:212-214` |
| 3. App Services | `security.md` H10 | H | Git edges run repo-controlled config and hooks next to the key, and push to an unauthorised URL. Hardening gaps CONFIRMED; exfiltration PLAUSIBLE. (sub-... | OPEN | `app/edges/git.cpp:251-287`, `app/edges/git.cpp:486-489` |
| 3. App Services | `security.md` H11 | H | The bench worker's PATHS check and domain binding can be bypassed. CONFIRMED. (sub-review) | OPEN | `app/edges/bench_worker.cpp:53-57`, `app/edges/git.cpp:536`, `app/edges/bench_worker.cpp:167-204` |
| 3. App Services | `security.md` H12 | H | Plays: `extra_vars` can override the connection, and host domains come from the caller. CONFIRMED (latent). (sub-review) | OPEN | `app/edges/plays_runner.cpp:179-185` |
| 3. App Services | `state.md` H1 | H | After a server restart without handover, every window command is refused (OutOfOrder) for good. | OPEN | `app/sync/server_sync.cpp:255-261`, `app/sync/sync.h:199-207`, `app/sync/server_sync.cpp:327-329` |
| 3. App Services | `state.md` H2 | H | A window restarted with the same client_id gets old acks for new commands, and the new commands never run. | OPEN | `app/sync/server_sync.cpp:308-326`, `app/sync/sync.h:243`, `app/cutover/cutover_e2e.cpp:732` |
| 3. App Services | `state.md` H3 | H | A bus message is delivered twice when a turn runs past the 10-minute lease. | OPEN | `app/bus/bus.cpp:437-447`, `app/bus/bus.h:24`, `app/bus/bus.cpp:1066` |
| 3. App Services | `state.md` H4 | H | Outbound bridge messages are lost when the relay fails, and a retry is refused as a duplicate. | OPEN | `app/bus/bus.cpp:599-606`, `app/bus/bus.cpp:682-697`, `app/bus/bus.cpp:529-531` |
| 3. App Services | `state.md` H6 | H | Several trace bindings cannot fail, or do not bind the model at all. | OPEN | `app/bus/models/CMakeLists.txt:46-47` |
| 3. App Services | `state.md` H7 | H | Commands are not exactly-once across a crash: the dedup record and the command's effects are written separately. | OPEN | `app/sync/server_sync.cpp:331-338` |
| 3. App Services | `whole.md` H2 | H | The shipped app runs AI drivers on a mock process host | OPEN | `app/engine/engine.cpp:565`, `app/drivers/process_posix.cpp:152`, `app/engine/engine.cpp:536-547` |
| 3. App Services | `whole.md` H3 | H | There is no production PQ-TLS transport or process runner, so the "over PQ-TLS" tools always fail | OPEN | `app/broker/mcp_server.cpp:22-46`, `app/tests/broker_walk.cpp:40`, `app/engine/engine.cpp:620-623` |
| 3. App Services | `drivers.md` M1 | M | The swap/handover hold is in-process only, and it loses data. | OPEN | `app/drivers/process_posix.cpp:128-139`, `app/drivers/sessions.h:221`, `app/drivers/tests/drivers_test.cpp:833-862` |
| 3. App Services | `drivers.md` M2 | M | The vendor CLI updater is not wired, and its quiet check ignores background children. | OPEN | `app/drivers/sessions.cpp:1289` |
| 3. App Services | `drivers.md` M3 | M | Transcript and queue grow without bound, and the whole session JSON is rewritten on every persist; at 64 MiB the session wedges. CONFIRMED (path), | OPEN | `app/store/store.h:24` |
| 3. App Services | `drivers.md` M4 | M | The persisted snapshot omits state the hold logic depends on. | OPEN | `app/drivers/sessions.cpp:12-80` |
| 3. App Services | `drivers.md` M5 | M | A turn's `Done`/`Error` is never matched to the turn id, and Antigravity closes the turn on any unrecognized `stopReason`. | OPEN | `app/drivers/adapters.cpp:2350-2357`, `app/drivers/sessions.cpp:943` |
| 3. App Services | `drivers.md` M6 | M | Production engine state is frozen or hard-coded. | OPEN | `app/engine/engine.cpp:574`, `app/engine/engine.h:43`, `app/engine/engine.cpp:584-600` |
| 3. App Services | `drivers.md` M7 | M | The nova CLI bridge turns 5 s of silence into a failure and relies on a global install. | OPEN | `app/engine/engine.cpp:159` |
| 3. App Services | `drivers.md` M8 | M | A process-group kill is skipped once the root process has been reaped, orphaning grandchildren. | OPEN | `app/drivers/process_posix.cpp:27-34` |
| 3. App Services | `drivers.md` M9 | M | `write_line` has no deadline. | OPEN | `app/drivers/process_posix.cpp:44-55` |
| 3. App Services | `drivers.md` M10 | M | Windows spawn leaks handles and leaves grandchildren running. | OPEN | `app/drivers/process_win32.cpp:259` |
| 3. App Services | `fable-whole.md` M11 | M | Replay guard breaks reconnecting MCP clients. | OPEN | `app/broker/mcp_server.cpp:110-121` |
| 3. App Services | `fable-whole.md` M15 | M | `--as` pinning in the nova bridge is filterable. | OPEN | `app/broker/ssh_github.cpp:262-268` |
| 3. App Services | `fable-whole.md` M16 | M | Second hand-written ML-DSA-65/Ed25519 in `app/drivers/pq_sign.cpp` | OPEN | `app/drivers/pq_sign.cpp` |
| 3. App Services | `fable-whole.md` M17 | M | A driver's output can put every session on a shared account out of credits, or lift the hold. | OPEN | `app/drivers/sessions.cpp:853-859` |
| 3. App Services | `fable-whole.md` M18 | M | A session that hits a limit with no reset time, or errors, is stuck down. | OPEN | `app/drivers/sessions.cpp:907-917` |
| 3. App Services | `fable-whole.md` M19 | M | Wakes are recorded but never sent. | OPEN | `app/drivers/sessions.cpp:667-670` |
| 3. App Services | `fable-whole.md` M20 | M | One bad stdout line drops the rest of the batch and can leave a turn open. | OPEN | `app/drivers/sessions.cpp:1004-1016`, `app/drivers/adapters.cpp:2036-2038` |
| 3. App Services | `fable-whole.md` M22 | M | Plays runner: unfiltered `extra_vars`; pinned ssh validated but unused; run record persisted only after the play. | OPEN | `app/edges/plays_runner.cpp:156` |
| 3. App Services | `fable-whole.md` M24 | M | Sync can send a valid empty snapshot; client table never erased. | OPEN | `app/sync/server_sync.cpp:93-131` |
| 3. App Services | `fable-whole.md` M25 | M | Bus outside-bridge send commits the dedup id before the relay. | OPEN | `app/bus/bus.cpp:598-607` |
| 3. App Services | `fable-whole.md` M26 | M | Cursor handover is not forward compatible and failure is fatal. | OPEN | `app/sync/session_cursor.cpp:1050-1128` |
| 3. App Services | `security.md` M2 | M | The ready file holding the link key is created world-readable. | FIXED | PR #1152 (`rowan/v2-core-link`: random 0600 key & ready_file); `app/engine/engine.cpp:1614-1616`, `app/engine/engine.cpp:505-508` |
| 3. App Services | `security.md` M7 | M | "PQ" is not enforced in shipped edges code. CONFIRMED. (sub-review) | OPEN | `app/edges/forge.cpp:266`, `app/edges/pq.cpp:85-87` |
| 3. App Services | `security.md` M12 | M | `ci_status` can report green while CI is pending, and only page 1 of check runs is read. CONFIRMED. (sub-review) | OPEN | `app/edges/forge.cpp:394` |
| 3. App Services | `security.md` M13 | M | The push-guard branch match is literal, and `is_safe_git_ref` allows `@{ * [ \ +`. PLAUSIBLE. (sub-review) | OPEN | `app/edges/git.cpp:68-85`, `app/edges/pq.cpp:204-213` |
| 3. App Services | `security.md` M14 | M | Edges commands have no deadline while their output pipes stay open. CONFIRMED. (sub-review) | OPEN | `app/edges/pq.cpp:286-308`, `app/broker/ssh_github.cpp:334-335` |
| 3. App Services | `security.md` M15 | M | `secrets exec` (admin only) is loosely scoped. CONFIRMED. (sub-review) | OPEN | `app/broker/ssh_github.cpp:648-681`, `app/broker/policy.cpp:257-268`, `app/broker/policy.cpp:418-419` |
| 3. App Services | `security.md` M16 | M | The forge builds API URLs from an unvalidated `repo.name`. PLAUSIBLE. (sub-review) | OPEN | `app/edges/forge.cpp:301` |
| 3. App Services | `state.md` M6 | M | `send_snapshot` can send an empty snapshot. | OPEN | `app/sync/server_sync.cpp:93-131` |
| 3. App Services | `state.md` M7 | M | Unknown-stage messages are surfaced only if new mail arrives for that session. | OPEN | `app/bus/bus.cpp:1281-1284`, `app/bus/bus.cpp:1100-1112`, `app/bus/bus.cpp:1033-1037` |
| 3. App Services | `state.md` M8 | M | The dispatch mutate lambda has side effects outside the store, which a retry or failed commit loses. | OPEN | `app/bus/bus.cpp:1077-1135` |
| 3. App Services | `state.md` M9 | M | Sync frames are capped at 32 MiB, and every bus change ships the whole bus blob. | OPEN | `app/sync/sync.h:32`, `app/sync/server_sync.cpp:406-409` |
| 3. App Services | `drivers.md` L1 | L | `turn_errored` is dead state. | OPEN | `app/drivers/sessions.cpp:903` |
| 3. App Services | `drivers.md` L2 | L | The "zero-alloc steady state" claim is not true of the real path. | OPEN | `app/drivers/protocol.h:247` |
| 3. App Services | `drivers.md` L5 | L | `run_git_direct` can deadlock and uses git from PATH. | OPEN | `app/drivers/memory_loader.cpp:163-215` |
| 3. App Services | `drivers.md` L6 | L | A third hand-rolled copy of Ed25519, ML-DSA-65 and SHA-2 lives in drivers. | OPEN | `core/tests/crypto_test.cpp:798-802` |
| 3. App Services | `drivers.md` L8 | L | Vendor CLI stderr is never captured. | OPEN | `app/drivers/process_posix.cpp:134` |
| 3. App Services | `drivers.md` L9 | L | Some maps are never pruned. | OPEN | `app/drivers/sessions.h:248` |
| 3. App Services | `drivers.md` L10 | L | A sibling session's text can lift the account's credit hold. | OPEN | `app/drivers/sessions.cpp:745-754` |
| 3. App Services | `fable-whole.md` L6 | L | `take_and_scrub_env` leaves the HMAC key in the initial environment block (`app/broker/broker_main.cpp:27-35`). | OPEN | `app/broker/broker_main.cpp:27-35` |
| 3. App Services | `security.md` L6 | L | Replay IDs are shared across callers. | OPEN | `app/broker/mcp_server.cpp:110-121`, `app/engine/engine.cpp:943` |
| 3. App Services | `security.md` L7 | L | Three JSON parsers disagree. | OPEN | `app/engine/engine.cpp:911-935` |
| 3. App Services | `security.md` L8 | L | `copy_to` / `copy_from` accept any absolute local path | OPEN | `app/broker/ssh_github.cpp:461` |
| 3. App Services | `state.md` L2 | L | Inconsistent duplicate handling on the bridge. | OPEN | `app/bus/bus.cpp:733-737` |
| 3. App Services | `state.md` L3 | L | "Zero-alloc" claim is false. | OPEN | `app/bus/bus.cpp:991`, `app/engine/engine.cpp:371-381`, `app/bus/bus.cpp:1001-1002` |
| 3. App Services | `state.md` L4 | L | Unbounded sets. | OPEN | `app/bus/types.h:339`, `app/bus/types.h:345` |
| 3. App Services | `state.md` L7 | L | Test faults compiled into production types. | OPEN | `app/bus/bus.cpp:1560-1580` |
| 3. App Services | `state.md` L9 | L | Unvalidated bridge sender. | OPEN | `app/bus/bus.cpp:762` |
| 4. App UI & Cutover | `fable-whole.md` C9 | C | The v1-to-v2 cutover reports success and leaves nothing running; the data it migrates is unread; a second run destroys the rollback. | PARTLY FIXED | PR #1228 guards `execute_cutover`/`recover_interrupted` default-OFF (`-DNEXUS_ENABLE_CUTOVER=OFF`); underlying cutover defects (Cutover C1-C5) remain OPEN; `app/migration/handover.cpp:1415-1417`, `app/migration/handover.h:169`, `app/migration/handover.cpp:583` |
| 4. App UI & Cutover | `fable-whole.md` H21 | H | The client lock is off and auto-granting. | OPEN | `app/engine/engine.cpp:1068`, `app/application/application_module.cpp:380`, `app/engine/engine.cpp:1053-1069` |
| 4. App UI & Cutover | `game.md` H7 | H | A broken view at app start leaves a blank panel with no error. | OPEN | `app/application/application_module.cpp:607-609`, `app/ui_kit/ui_panel_runtime.cpp:77-104` |
| 4. App UI & Cutover | `fable-whole.md` M30 | M | Migration clock is a constant; wrong data migrated silently. | OPEN | `app/migration/v1_parsers.h:74`, `app/migration/handover.cpp:403` |
| 5. Game & Sprint | `fable-whole.md` C10 | C | Live Starlark reload does not exist in a real binary; a broken script stops the server opening. | PARTLY FIXED | PR #1247 (`c225a8733`) merged for startup/reload harness; live reload in running server binary tracked under Patrick L3(c) |
| 5. Game & Sprint | `game.md` C5 | C | There is no authorization: grants always pass, and callers choose their own identity. | OPEN | `app/engine/engine.cpp:829-833`, `app/engine/engine.cpp:962-971`, `app/engine/engine.cpp:924-935` |
| 5. Game & Sprint | `game.md` C6 | C | Cross-slice, noted because it lets anyone run processes and reach secrets. CONFIRMED by reading. | OPEN | `app/engine/engine.h:47`, `app/engine/engine.cpp:946-960`, `app/engine/engine.cpp:160-166` |
| 5. Game & Sprint | `fable-whole.md` H23 | H | `scripts/policy/*.star` enforces nothing. | OPEN | `scripts/policy/credentials.star:1`, `scripts/policy/ssh_github.star:1` |
| 5. Game & Sprint | `game.md` H5 | H | Sprint fidelity (sub-review; I spot-checked land, dispatch and CAS). Mostly | OPEN | `scripts/sprint/card_machine.star:736-839`, `scripts/sprint/run.star:90`, `scripts/sprint/card_machine.star:457-466` |
| 5. Game & Sprint | `game.md` H6 | H | Fleet fidelity (sub-review; I spot-checked teardown, `api_write` and the grants). Mostly | OPEN | `scripts/fleet/orchestrator.star:149-156`, `scripts/fleet/guards.star:103-104`, `scripts/fleet/inventory.star:119-139` |
| 5. Game & Sprint | `game.md` H8 | H | The view palette doesn't match the spec. | OPEN | `scripts/views/theme.star:59-61`, `docs/ui-spec/11-toolkit.md:300-316`, `docs/ui-spec/04-transcript.md:582-583` |
| 5. Game & Sprint | `game.md` H9 | H | Test-only builtins are callable by production scripts. | OPEN | `app/engine/engine.cpp:896-901`, `scripts/views/host/views_host.cpp:252` |
| 5. Game & Sprint | `fable-whole.md` M27 | M | `land_card` is not atomic across its side effect. | OPEN | `scripts/sprint/card_machine.star:754-765` |
| 5. Game & Sprint | `game.md` M4 | M | The engine's sprint CAS lies about versions and errors. | OPEN | `app/engine/engine.cpp:741`, `app/store/store.cpp:615`, `app/engine/engine.cpp:744-746` |
| 5. Game & Sprint | `game.md` M5 | M | There are five forked Starlark hosts. | OPEN | `app/starlark/rust/Cargo.toml:1`, `scripts/views/rust/Cargo.toml:1` |
| 5. Game & Sprint | `game.md` M6 | M | Theme and config changes are not fully checked. | OPEN | `scripts/views/theme.star:222-264`, `docs/ui-spec/03-chrome.md:207-245`, `scripts/views/theme.star:340-348` |
| 5. Game & Sprint | `game.md` M7 | M | A failed view reload repeats and leaves a stale error. | OPEN | `scripts/views/host/views_host.cpp:912-960` |
| 5. Game & Sprint | `game.md` M8 | M | Sprint reads made outside the CAS are acted on inside it. | OPEN | `scripts/sprint/card_machine.star:65-69` |
| 5. Game & Sprint | `game.md` M9 | M | Window keys differ from spec §10.2. | OPEN | `scripts/views/workspace.star:93` |
| 5. Game & Sprint | `whole.md` M8 | M | The game clock wraps and can be set from Starlark — CONFIRMED by reading | OPEN | `app/engine/engine.cpp:889-893`, `app/engine/engine.cpp:896-900`, `scripts/sprint/run.star:49` |
| 5. Game & Sprint | `game.md` L1 | L | Unit tests depend on real time. | OPEN | `app/starlark/tests/starlark_test.cpp:582`, `scripts/views/tests/views_bench.cpp:123`, `scripts/views/tests/views_test.cpp:370` |
| 5. Game & Sprint | `game.md` L4 | L | Some checks can't fail or measure nothing. | OPEN | `scripts/fleet/records.star:524`, `app/engine/engine.cpp:1786` |
| 5. Game & Sprint | `game.md` L5 | L | A test hook sits in a production grant check. | OPEN | `scripts/fleet/records.star:436` |
| 5. Game & Sprint | `game.md` L6 | L | Reserve lease IDs are reused. | OPEN | `scripts/tools/reserve_policy.star:39` |
| 5. Game & Sprint | `game.md` L7 | L | `queue` and `check` output differ from nova-sprint | OPEN | `scripts/sprint/mcp_verbs.star:122-129` |
| 6. Whole-System / Fable | `fable-whole.md` C7 | C | The engine has no caller identity, and exposes an unauthenticated raw CLI bridge. | OPEN | `app/engine/engine.cpp:1281`, `app/engine/engine.cpp:947-960`, `app/engine/engine.h:47` |
| 6. Whole-System / Fable | `whole.md` C5 | C | `nexus-engine ssp-server` uses a key derivable from the source, listens on all interfaces, and runs a remote exec bridge — CONFIRMED by reading | PARTLY FIXED | PR #1152 fixes link key; `0.0.0.0` bind & `nova.cli.bridge` remain OPEN; `app/engine/engine_main.cpp:32-36`, `app/engine/engine_main.cpp:52`, `app/engine/engine_main.cpp:163` |
| 6. Whole-System / Fable | `whole.md` H5 | H | The window under core has no sync, so every view renders mock state | OPEN | `app/engine/engine.cpp:1508`, `app/engine/engine.cpp:1081`, `app/engine/engine.cpp:1119-1123` |
| 6. Whole-System / Fable | `whole.md` H7 | H | The engine hard-codes caller identity: every call is "emma", owner "glenn" | OPEN | `app/engine/engine.cpp:937-942`, `app/engine/engine.cpp:1281`, `app/engine/engine.cpp:1654` |
| 6. Whole-System / Fable | `fable-whole.md` M7 | M | Link key written to a default-mode file. | FIXED | PR #1152 (`rowan/v2-core-link`); `app/engine/engine.cpp:1611-1617` |
| 6. Whole-System / Fable | `fable-whole.md` M9 | M | Debug crash channel and demo scaffolding in the product handler. | OPEN | `app/engine/engine.cpp:1276-1278` |
| 6. Whole-System / Fable | `fable-whole.md` M31 | M | The "whole-stack E2E" has the test playing core; scale claims overstated. | OPEN | `tests/v2_full_stack_e2e_test.cpp:56-139` |
| 6. Whole-System / Fable | `whole.md` M5 | M | The flagship e2e test and the app's `Nexus.app` are scripted demonstrations | OPEN | `app/engine/macos_client_main.mm:137-283`, `app/engine/engine.cpp:1276` |
| 6. Whole-System / Fable | `whole.md` M13 | M | The SSP server's per-channel buffer grows without limit — CONFIRMED by reading | OPEN | `app/engine/engine.cpp:1644-1650` |
| 6. Whole-System / Fable | `fable-whole.md` L9 | L | Unbounded UI tree depth can overflow the stack instead of falling back (`ui_arena.cpp`, `app/engine/engine.cpp:303`). | OPEN | `app/engine/engine.cpp:303` |
| 6. Whole-System / Fable | `whole.md` L2 | L | JSON-RPC replies always carry `"id":1` | OPEN | `app/engine/engine.cpp:931-935` |

| 2. App Foundation | `exit-redaction` C1 | C | Production exits bypass `vault::StreamRedactor` (zero production callers outside `app/vault/`): driver transcripts, window/UI surfaces, direct Engine RPCs, job logs/disk files/audit, and Starlark audits emit unredacted bytes; 3 disconnected non-streaming redactors lack vault secrets. | PARTLY FIXED | Merged on `origin/v2`: PR #1261 (`1e55a09ab`, 2b jobs + shared `vault::Redactor`), PR #1266 (`358544337`, 2a drivers), PR #1262 (`352657acc`, 2c MCP/RPC), PR #1263 (`b1bd0f3a3`, 2d bus). Open: PR #1268 (2e audit/forge) |
| 2. App Foundation | `exit-redaction` C2 | C | `edges::Redactor::redact` PEM-body leak: only renames `"PRIVATE KEY-----"` to `"[REDACTED_KEY]-----"`, leaving the entire base64 private-key body intact; `edges::run_command` also writes raw unredacted bytes to `jobs.append_log` before redacting `out.output`. | PARTLY FIXED | Merged on `origin/v2`: PR #1260 (`ae1337cf1`, PEM-body fix in `app/edges/pq.cpp`), PR #1261 (`1e55a09ab`, `JobManager::append_log` stream redaction). Open: PR #1268 (2e `edges::Redactor`/`ForgeClient` delegation) |

---

## Exit-Redaction Shape Audit (historical baseline `bafd4695`; choke points 2a–2d merged, 2e open in PR #1268)

`vault::Redactor` + `vault::StreamRedactor` (`app/vault/include/nexus/vault/redactor.h:43,73`, `app/vault/src/redactor.cpp:439-461`) is the only streaming, chunk-boundary-safe, PEM-body-scrubbing, dynamic-secret-aware redactor in the repo — and has **zero production callers outside `app/vault/`** (only `app/tests/engine_foundation_bench.cpp:290`).

### Exit Surface Inventory

| Exit Surface | Verified `file:line` (`origin/v2` `bafd4695`) | Redactor Running Today | Gap |
|---|---|---|---|
| **Driver transcripts** (AI stdout/deltas -> `growing_text`, `transcript`, store) | `app/drivers/sessions.cpp:55-70, 519, 769-772, 791, 1193` | **None** | Raw AI output written directly to snapshot & persisted store. |
| **Window / UI surfaces & transcript** | `app/window/transcript.cpp:997-1135`, `app/engine/engine.cpp:1186-1230` | **None** | Renders replicated records & Starlark UI strings straight to RGBA. |
| **Bus payloads** (messages, scheduled wakes, board notes) | `app/bus/bus.cpp:480-493, 1334-1362, 1497-1509` | `bus::SecretScanner` (`SecretPolicy::Refuse` default) | Pattern-only; not fed dynamic secrets from `VaultStore`. |
| **Job logs, disk log files, & tail** | `app/jobs/runner.cpp:363-364, 578-589`, `app/edges/pq.cpp:292, 311` | **None** on `append_log`/`tail_log`/`log_file_path`; `edges::Redactor` only on `out.output` | Raw secrets hit disk (`log_file_path`) and `tail_log` unredacted; `out.output` is post-hoc non-streaming; `UnifiedServerEngine` passes `nullptr` (`app/engine/engine.cpp:563,565`). |
| **MCP results, errors, & broker audit** | `app/broker/policy.cpp:851-891`, `app/broker/mcp_server.cpp:129, 148, 161, 196` | `broker::DefaultSecretRedactor` | Non-streaming; no PEM key scrubbing; not synced with `VaultStore` (only ad-hoc `register_secret` in `ssh_github.cpp` / `social_services.cpp`). |
| **Direct Engine RPCs** (`starlark.call`, `store.get`, `nova.cli.bridge`, `bus.status`) | `app/engine/engine.cpp:912-1040` | **None** (only `"jsonrpc":"2.0"` at `:948` hits `broker_`) | Direct `{"op":...}` replies bypass redaction completely. |
| **Forge / external commands** (`GitEngine`, `BenchWorker`, `PlaysRunner`, `forge.cpp`) | `app/edges/pq.cpp:157-175, 292, 311`, `app/edges/forge.cpp:269-279, 521-523` | `edges::Redactor` | **PEM-body leak** (`pq.cpp:172-174` replaces only `"PRIVATE KEY-----"`, leaving the entire base64 key body intact); empty `owned_redactor_` in `UnifiedServerEngine`. |
| **Audit logs** (jobs, Starlark, vault, store) | `app/jobs/audit.cpp:76, 93-101`, `app/starlark/starlark.cpp:356-359, 595-601`, `app/vault/src/vault_seat.cpp:68-70` | **None** on jobs/Starlark (`sanitize_field` strips only `	`/`
`); vault logs names/pubkeys only | Free-form `detail` / `summary` / trace fields in `jobs::AuditLog` and `CapabilityHost` are unredacted. |

### Proposed Unified Shape (for Glenn/Rowan to settle before building)

1. **Immediate standalone point-fix (no design gate)**: Fix `edges::Redactor::redact` (`app/edges/pq.cpp:172-174`) to scrub the full `-----BEGIN ... PRIVATE KEY-----` through `-----END ... PRIVATE KEY-----` block (including base64 body), with a red-first test.
2. **One shared `vault::Redactor` instance owned by `UnifiedServerEngine`** (fed live secret values from `VaultStore` on `accept_secret`/`unwrap_secret` and zeroed on teardown), driving `vault::StreamRedactor` at **5 choke points** instead of per-caller scrubbing:
   - **Choke point 1 — `DriverSessionManager` output ingress (`app/drivers/sessions.cpp`)**: one `vault::StreamRedactor` per active session turn scrubbing streaming deltas *before* `growing_text` and `SessionSnapshot::transcript` (protects transcripts, sync, and window display in one place).
   - **Choke point 2 — `JobManager::append_log` (`app/jobs/runner.cpp`)**: one `vault::StreamRedactor` per job scrubbing every chunk *before* `LogRing` and `log_file_path` on disk (covers `edges::run_command`, `tail_log`, and disk logs simultaneously; eliminates post-hoc redaction in `pq.cpp:311`).
   - **Choke point 3 — `UnifiedServerEngine::handle_rpc` + `McpServer` (`app/engine/engine.cpp`, `app/broker/mcp_server.cpp`)**: wire `McpServer`'s `redactor_override` to a thin adapter over the shared `vault::Redactor`, and scrub direct `{"op":...}` replies at the `handle_rpc` exit (retires `broker::DefaultSecretRedactor`'s duplicate rules).
   - **Choke point 4 — `BusEngine` (`app/bus/bus.cpp`)**: keep `SecretPolicy::Refuse` as the policy decision, backed by the shared `vault::Redactor` so dynamic vault secrets are caught alongside static patterns.
   - **Choke point 5 — Audit & Forge sinks (`app/jobs/audit.cpp`, `app/starlark/starlark.cpp`, `app/edges/forge.cpp`)**: scrub `detail`/`summary`/`trace` strings and forge responses through the shared `vault::Redactor` (retiring `edges::Redactor` as a separate implementation).
