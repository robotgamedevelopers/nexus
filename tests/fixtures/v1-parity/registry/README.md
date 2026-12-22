# v1 parity fixture: registry (nexus_registry, nexus_config)

v1's behaviour (release v1.0.80, `6f6b54693`) for the two registry tools, as data: inputs and the exact answer an AI
gets back. The behaviour test that drives v2 with it is `tests/behaviour/v1-parity/registry/`.

| File | What |
| --- | --- |
| `cases.json` | 79 cases (65 nexus_registry, 14 nexus_config) and the v1 `tools/list` entries of both tools |
| `overrides.json` | deliberate v2 differences: one JSON merge patch per case, applied by the shared loader |
| `nova-config` | the stub nova-config every case runs against: POSIX sh builtins, synthetic records, no store, no network |
| `gen_cases.py` | writes both files above (`python3 -I gen_cases.py <v1.0.80's drivers/rpc/nexus_rpc/tools.json>`) |
| `v1-verify/` | Go tests that run every case through v1's own code, to prove the fixture is v1's |

All data is invented: AIs `quill` (the admin) and `wren` (any other AI), hosts `alder`, `birch`, `cedar`, `p01`..`p42`,
addresses in 10.0.0.0/8, and a made-up registry password `pg-synthetic-7f3a`.

## overrides.json

`cases.json` stays the generator's record. A deliberate v2 difference goes in `overrides.json` beside it, read by
`tests/behaviour/v1-parity/common/overrides.h`. A missing file means no overrides. The file is
`{"about": "<one line>", "overrides": [{"case": "<the case name>", "reason": "<one sentence>", "patch": { ... }}]}`.
`patch` is a JSON merge patch on that case. The test prints `v1_parity_registry: named difference: <case>: <reason>`
for each one, and ends `v1_parity_registry: N cases, D named differences, F failed`. An entry that names no case, has
an empty reason, or leaves the case unchanged fails the test with exit 2.

## A case

```json
{"name": "...", "tool": "nexus_registry" | "nexus_config", "caller": "wren",
 "arguments": {...},                       // the tools/call arguments, as an AI sends them
 "grants": {"text": "...", "mode": "0600"},  // optional: the server directory's tool-grants file
 "stub_mode": "garbage",                   // optional: the stub's inventory --list answers something not JSON
 "store": "empty",                         // nexus_config: nexus's own records hold nothing
 "expect": {"is_error": bool, "text": "..."},// the tool result: isError and its one text, byte for byte
 "ran": ["inventory", "--list"] | null,    // nexus_registry: nova-config's argv (null: it must not run at all)
 "source": "file:lines in main"}
```

`<server>` in a text is the server directory (where `tool-grants` is). `callers` says who is admin. The stub logs each
call's arguments, joined by `|`, to `nova-config.calls` beside itself; `ran` is checked against that.

## What v1 does (and where)

nexus_registry: `drivers/claude/src/registry.ts` -> `nexus-secrets mcp-call` -> `tools/secrets/mcp.go:220-240`
-> `tools/secrets/registry.go`, `registry_inventory.go`; words from `tools/capabilities/{grants,hints,registry}.go`.

- **Runs nova-config with the AI's args exactly**: no `--as`, nothing added (registry.go:31-43). The caller is
  `NOVA_ACTOR`, the registry's address `NOVA_PG_DSN`, its password `NOVA_PG_PASSWORD` (moved there from the store's
  `NOVA_PG_CONFIG_PASSWORD` and that name unset: capabilities/registry.go:45-47). The password never reaches the AI:
  output shows `<NOVA_PG_CONFIG_PASSWORD>` (store_exec.go:96-108).
- **Reads, for every AI** (registry.go:85-155): `help [w [w]]`, `schema`, `inventory [--list | --host|--group|--hosts X]`,
  `history [kind [name]] [--since t] [--max n] [--json]`, `<kind> list [--json]`, `<kind> show <name> [--json]`; kinds
  machine, service, friend, harness, provider, model, rented. Any other shape: the one-line `REFUSED` text.
- **Writes** (`<kind> add|set|remove <name> ...`): the admin, or an AI with `registry.<kind>.<op>` in tool-grants; else
  `nova-config: <kind> <op> ` + the shared capability refusal (registry.go:162-177; grants.go:89-105;
  tests/policy/refusal_cases.json). tool-grants counts only as a 0600 file of the server's login, and one malformed
  line voids it all (grants.go:19-55).
- **--pg, --actor, --output** (one or two dashes, with or without `=`) from a non-admin AI: refused before anything
  runs (registry.go:77-95), granted write or not.
- **friend watch**: refused for every AI, the admin too, with the calls that answer at once (registry.go:162-183).
- **The admin runs any args as given**, even `--pg` (registry.go:166-168, registry_permit_test.go:105-115). Faithful
  to v1 in cases.json. v2 refuses those flags for the admin too, and overrides.json records that difference.
- **inventory** is shaped from one `inventory --list` (registry_inventory.go): bare = a summary (groups sorted, at
  most 40 hosts a line, then ` ... +N more`); `--group`/`--hosts` = nova-config's JSON shape, Go `MarshalIndent`
  (two spaces, keys sorted) + newline; unknown group or host, or an answer that is not JSON, is an error naming the
  way on; `--host` and `--list` pass through.
- **nova-config's words**: success is its output as is; a non-zero exit is an error with its output, trailing newlines
  trimmed (mcp.go:236-238; tool-helper.ts: isError). `next:`/`run:` hints naming nova-config become the
  `nexus_registry {"args":[...]}` call, `--actor`/`--as`/`--pg` and their values dropped (hints.go).

nexus_config: `drivers/claude/src/config.ts` -> `nexus-config mcp-call` -> `tools/config/call.go`. It is nexus's own
record store, not the fleet registry, so the stub is not used; the fixture pins what it answers before or without
reading a record: the invalid-arguments line (`configActions`), `invalid watch cursor`, `runId only applies to fleet
jobs`, the capability refusal for `config.<kind>.<op>` (no admin bypass: the admin needs the grant too), and the
empty-store inventory answer (`noInventory`).

## Proof the fixture is v1's

`v1-verify/` runs every case through v1's own code: `registry_v1_parity_test.go` (copy into `tools/secrets` at
`01058c7a`; again at v1.0.80, see below) calls `mcpVaultOn` as the driver does, with the stub really run by v1's `/bin/sh` password script;
`config_v1_parity_test.go` (copy into `tools/config`) calls `call`. With `NEXUS_PARITY_FIXTURE=<this directory>`:
2026-12-15 on amd-2, go 1.26.8: 65/65 and 14/14 passed. Again at v1.0.80 (`6f6b54693`), 2026-12-22 on hulk, go 1.26.12:
both tests pass over the regenerated `cases.json`.

## Seams the v2 test needs

- `BrokerDirectory::server_dir` (string): where tool-grants is. Found at compile time; absent, every case that needs it
  fails and says so.
- `CallerContext::is_admin` (exists) for the admin mark; `BrokerDirectory::raw_secrets_for_tests` (exists) holds the
  registry password under `NOVA_PG_CONFIG_PASSWORD`.

## Wiring (not in this card's paths)

The test is labelled `v1-parity` and expected to fail until the port lands, so it is added behind an option, off by
default, in `app/CMakeLists.txt` (after the `if(NEXUS_APP_TESTS) ... add_subdirectory(tests) ... endif()` block, line 423
at e7a726da4; it needs only `nexus_app_broker`, so it builds without the unified engine or cargo). On 2026-12-15 the test
built on amd-2 with the `add_subdirectory` line alone, uncommitted, under `cmake -S app -DNEXUS_APP_TESTS=ON`:

```cmake
option(NEXUS_V1_PARITY_TESTS "Register the v1-parity behaviour tests (fail until each port lands)" OFF)
if(NEXUS_V1_PARITY_TESTS)
    add_subdirectory(${PROJECT_SOURCE_DIR}/../tests/behaviour/v1-parity/registry v1_parity_registry)
endif()
```

## Not covered

Timeouts (v1: the call's `timeoutSeconds`, default 120, and nexus_secrets exec's timed-out line: needs real time),
the 1 MiB output cap, nexus_config's record answers (`<kind> list/show` JSON, `friend watch` cursors, fleet jobs,
commit-guard): those read nexus's own store, a separate port.
