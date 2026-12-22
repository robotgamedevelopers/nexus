# Audit of nexus v2, 2026-12-22

Seven reviewers read `origin/v2` at `e78f32ba9` (#2136), one area each, with areas overlapping on purpose. Nobody built or ran anything: every finding comes from reading the code, and each report marks what it could not confirm as UNVERIFIED. The coordinator then read the cited code for the headline findings before relying on them (listed at the end).

The owner's goal for this audit, 2026-12-22: get v2 ready so it can be swapped in for v1, at parity with the current v1 build (main at `ce84b33be`, v1.0.80). The ordered list of fixes is the first table in [ROADMAP.md](../../ROADMAP.md#swap-v1-for-v2-the-fixes-required-in-order). Each task's note names the finding it closes.

## Reports

| Report | Area | Critical | High | Medium | Low |
|---|---|---:|---:|---:|---:|
| [01-security.md](01-security.md) | Identity, grants, listeners, vault, wall | 0 | 2 | 4 | 10 |
| [02-drivers.md](02-drivers.md) | Drivers and real turns | 2 | 9 | 7 | 5 |
| [03-window.md](03-window.md) | The window and the Mac desktop | 1 | 7 | 9 | 5 |
| [04-tools.md](04-tools.md) | MCP tool parity with v1 | 3 | 7 | 6 | 3 |
| [05-migration-models.md](05-migration-models.md) | Migration, cutover, formal models | 4 | 8 | 5 | 3 |
| [06-engine-bus-starlark.md](06-engine-bus-starlark.md) | Engine, bus, store, Starlark | 1 | 4 | 11 | 9 |
| [07-docs-ci-prs.md](07-docs-ci-prs.md) | Docs, CI, the PR queue ([07-prs.tsv](07-prs.tsv)) | 16 doc findings, CI status, 409 PRs sorted | | | |

Several findings appear in two reports (the tool connection, the script caller, the server id, the fault switch in the registry script). Counted once, there are about 120.

## What the audit found, in one paragraph

The kernel (`core/`) is in good shape, and the bus's timers, the board and the post-quantum vault are real. The application on top cannot yet do a day's work. No AI is handed its nexus tools, and the broker behind them cannot run a program. No provider has completed a real turn, and every AI but the admin is walled off from its own sign-in files. The bus commits to disk on every tick and never prunes. The window is not v1's window: it was written without Prax, against the settled design. No importer can read a current v1 server directory, and nothing imports side by side. No v2 head has had a fully green CI run since 2026-12-11.

## Rulings and corrections made during the audit

- **The v2 window is Prax.** The owner, 2026-12-22, asked whether v2 ships v1's Prax window carried into the application layer or the Prax-free window of 2026-12-06: "we go with prax. that's the whole point!" The roadmap's window gate is written to that.
- **Security H-3 is withdrawn.** The owner's rule of 2026-11-26 says the desktop client has no separate nexus unlock. The report carries a correction at its top.

## Headline findings the coordinator read in the code

| Finding | Where | Result |
|---|---|---|
| Tools C1: Claude starts with no MCP configuration | `app/drivers/wall_spec.cpp:1306-1327` | Confirmed |
| Tools C2: the engine's broker has no process runner, TLS, vault or accounts | `app/engine/engine.cpp:1609-1667` | Confirmed |
| Security H-1: `store.put` and `store.get` are guarded by a deny-list | `app/engine/engine.cpp:3284-3322` | Confirmed |
| Security H-3: the lock is disabled with a stand-in authenticator | `app/engine/engine.cpp:3362-3385` | Confirmed as code, withdrawn as a defect |
| Drivers F-C1: a walled driver is not granted its account home | `app/engine/wall_enforcer.cpp:411-433`, `app/wall/policy.cpp:1563-1605`, `:1762` | Confirmed |
| Drivers F-H2: only Codex has a boot gate before the first prompt | `app/drivers/sessions.cpp:1110-1130`, `:1243-1250` | Confirmed |
| Drivers F-H5: the bus sink answers FailedStart for a driver that is not alive | `app/engine/engine.cpp:88-92` | Confirmed |
| Window H4: text is drawn by `draw_text_8x16`; the app links no Prax | `app/engine/engine.cpp:410`, `app/CMakeLists.txt:1-2`, `app/window/cmake/app_window_inputs.cmake` | Confirmed |
| Engine C1: every bus mutation puts `bus.meta` | `app/bus/bus.cpp:345-362`, `app/engine/engine.cpp:977-981` | Confirmed; the fsync cost was not traced |
| Migration M1: the importer refuses any symlink, and v1 keeps `current` as one | `app/migration/v1_parsers.cpp:2007`; main `src/server/builds.cpp:1070` | Confirmed |
| Migration M2: `house` is read as a file; v1 keeps a directory | `app/migration/v1_parsers.cpp:2261`; main `src/server/house.h` | Confirmed |
