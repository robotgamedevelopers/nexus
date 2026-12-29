# Tool day

Keep the v1 fixture unchanged. Use a Linux Clang unified build with
`NEXUS_PRAX_WINDOW=ON`. From the build directory run

```sh
cmake --build . --target app_tool_day -j 8
ctest -j 5 --no-tests=error --output-on-failure -R '^app_tool_day_'
```

So run, a day fails on what has been mended in v2 (`mended` in `tool_day.py`: a repair adds
its keys) and prints the other differences as `OTHER`. `TOOL_DAY_FOCUS=all` fails on every
difference from v1, the known ones too. For the plain-language repair alone run

```sh
TOOL_DAY_FOCUS=prose ctest -j 5 --no-tests=error --output-on-failure -R '^app_tool_day_'
```

This still runs all 560 calls. It requires every response ID, the scenario
checks, and all 186 prose checks. It prints other differences as `OTHER`.
The two runs per harness use “routine checks” and “basic checks” beside the same
quoted source. Each day has fresh state and a synthetic clock. Results go to
`Testing/Temporary/LastTest.log`. Save it before the next CTest run.

| Seed | Primary seat | Expected tools | Calls per run |
| --- | --- | ---: | ---: |
| 1 | Claude | 27 | 54 |
| 2 | Codex | 27 | 54 |
| 3 | Antigravity | 28 | 56 |
| 4 | Grok | 30 | 60 |
| 5 | Muse | 28 | 56 |

## What the comparison observes

The test opens the real server and Desktop with scripted child processes.
It submits MCP JSON-RPC to each running session's virtual endpoint during a
held turn. It checks the returned list, including full descriptions and input
schemas, then calls each expected tool with ordinary and invalid arguments.
It checks error status and selected text or facts. `WORDING` records accepted
differences in refusal text. The tool results use fake processes, a synthetic
registry, temporary accounts and inert values. Unlinked services should explain
what is missing. No vendor SDK, external service or installed helper is needed.

The notice checks read the actual requests the engine writes to each mock.
The batch waits behind a bus hold so that the first send cannot open a turn on
its own. Muse can put one prompt in two fields of one frame. Count frames for
delivery. The window reconnect, v2 driver restart and server restart are separate
events. The server stops with a running parent and child. The first recovery
turn must explain the interruption and the child's unknown outcome, once.

## Reference points in v1.0.80

- `drivers/rpc/nexus_rpc/{tools.json,served.py,project_tools.py}` and
  `drivers/claude/src/{driver.ts,served.ts}` give the catalog and timeout defaults.
  The test checks the fixture bytes before using them.
- `bus_tool.py`, `driver.py`, `house_tool.py`, `broker_tools.py`, `nova_tool.py`,
  `drivers/claude/src/bus-sender.ts` and the helpers under `tools/` supply the
  call and refusal checks. These compare selected facts across the two releases.
- `src/sync/hub.cpp` and `src/sync/notes.cpp` give the direct-tab header,
  scheduled messages, compaction marker and text-goal timing.
- `src/server/supervisor.cpp` and `supervisor.h` give the batch, account switch,
  interrupted prompt and ended-work notice. `src/server/drivers.cpp` selects
  native goals on Claude, Codex and Grok.
