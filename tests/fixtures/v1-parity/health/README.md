# v1 parity fixture: nexus_health and nexus_version (card v2w-fix-health)

v1's behaviour for the two status tools, as data: what the driver and server know -> the exact text the AI reads.
v1 is release v1.0.80 (`6f6b54693`). Every line number below is at main `01058c7a` (v1.0.73), where the fixture was
first written; the cited code gives the same answers at v1.0.80. All names, ids, versions and numbers are invented.

The acceptance test that drives v2 with these files is `tests/behaviour/v1-parity/health/`.

## Files

| File | Cases | What |
|---|---|---|
| `health_cases.json` | 58 | `nexus_health`: drops, bus, sub-agents, meter -> the four-part answer |
| `version_cases.json` | 10 | `nexus_version`: server version, build, commit, links, installed app -> the two-line answer |
| `tools_cases.json` | 2 listed + 3 calls | `tools/list` entries (name, description, inputSchema) and what each tool does with fields it does not take |
| `gen_v1_health_fixture.py` | | writes the three JSON files from main's own code (below) |

73 cases in all (58 + 10 + 2 + 3).

## Where the words come from

v1 defines nexus_health's words once, in `tests/driver/health_cases.json` and `tests/driver/slots_cases.json`, and two
drivers say them: the rpc driver (`drivers/rpc/nexus_rpc/health.py` `health_text` 236-243, `bus_line` 215-234,
`meter_line` 161-212, `fmt_tokens` 14-24, `fmt_cost` 27-40, `_quota_text` 43-47; `spawn_slots.py` `running_readout`
99-113, `SpawnSlots.readout` 182-195; `driver.py` `Turn.health` 1024-1040, `Turn.capacity` 1063-1091) and the Claude
driver (`drivers/claude/src/health.ts` `healthText` 150-155, `busLine` 126-145, `meterLine` 81-124; `slots.ts`
`runningReadout` 15-23). v1's own suite holds them word for word equal
(`drivers/rpc/test_health_cases.py`, `drivers/claude/test/unit/health-cases.test.ts`).

`gen_v1_health_fixture.py` imports main's rpc modules and answers every case with them:

- the 15 cases of main's `tests/driver/health_cases.json`, verbatim, with the capacity string written as the structured
  input that makes it (the generator refuses to write if its answer or capacity differs from main's corpus);
- the 14 cases of main's `tests/driver/slots_cases.json`, each as the capacity of a whole answer (bus none, no meter),
  checked against main's readout the same way;
- 29 edge cases main's corpus does not name (each case's `source` names the main lines it pins): a singular count and
  the server's where-clause, a reply without `Waiting `, an error's first line with its dots trimmed; one and three
  drops; stalled sub-agents (`stalled, no step for Nm: ...`, unlabelled); one background program; Muse holder objective
  cut at 120, holder without objective, occupied no more than used, more than 16 holders; context window only, context
  only, a zero window; token rounding at 999,949 / 999,950 / 1,049,999 / 1,050,000; cached = read + write, a negative
  cached count taken as none; negative input drops the tokens part; cost at a cent and over, under a cent with two to
  four places, rounding to $0.0001, negative cost left out; quota spans in m/h/d sorted by span then model, percent
  rounding half up and clamped, invalid rows dropped, only invalid rows is no usage, an empty snapshot.

nexus_version's reply is the server's: `src/server/server.cpp` `formatVersionReply` 4146-4174 (from
`Server::versionCall` 2236-2248: `NEXUS_VERSION`, the server's build, the source commit, each connected link's client
id and Hello version, the clients of the last swap, and `Nexus.app`'s `CFBundleShortVersionString` from
`~/Applications` then `/Applications`, read by `installedClientVersion` 2206-2232). The generator carries a
line-for-line transliteration and refuses to write unless it reproduces the three expectations of main's
`tests/link/link_unit.cpp` `version_helpers_and_client_hello_version` 487-497; the other seven cases are that function's
remaining branches (no server version, build without commit, commit without build, active over swapped plus installed,
several swapped, a link with no client id, installed app with nothing connected).

The listing (`tools_cases.json` `listed`) is `drivers/rpc/nexus_rpc/tools.json` 29-36 and 1154-1161, the one definition
both drivers serve. The calls: `nexus_health` never reads its arguments (`project_tools.py` 1211-1212; the Claude
driver's empty shape strips them), so it answers as usual; `nexus_version` refuses an unknown field by name
(`house_tool.py` 287-290, `Unknown field "verbose".`); naming another AI is refused (`house.test.ts` 186,
`test_house_tool.py` 143), and there the parity is the refusal, not v1's words: v2 refuses identity fields at the MCP
surface before any tool (`app/broker/mcp_server.cpp` `has_caller_spoof_key`), which is v2's architecture and stays.

## Left out, on purpose

- v1's "This nexus server does not offer nexus_version." and "Use nexus_version from a live nexus session on a server
  that offers it." (`driver.ts` 1040-1047, `src/server/drivers.cpp` 2731-2741): v1 offers the tool only when the server
  line names `version`; v2's broker always lists it, so there is no v2 state that says these.
- How the inputs are gathered (the driver's pending query to the bus, telemetry from each harness's events, reading
  Info.plist): those are the port's, and v1's own tests cover them (`health-cases.test.ts`, `test_driver.py` 3579ff,
  `link_unit.cpp` 457-474). This fixture pins what the AI reads given those inputs.

## Regenerating

```sh
mkdir -p /tmp/v1-main && for f in drivers/rpc/nexus_rpc/health.py drivers/rpc/nexus_rpc/spawn_slots.py \
    drivers/rpc/nexus_rpc/tools.json tests/driver/health_cases.json tests/driver/slots_cases.json; do
    git show v1.0.80:$f > /tmp/v1-main/$(basename $f); done
python3 -I tests/fixtures/v1-parity/health/gen_v1_health_fixture.py /tmp/v1-main tests/fixtures/v1-parity/health
```

It prints `health 58, version 10, listed 2, calls 3` and leaves the three JSON files byte for byte as committed.
