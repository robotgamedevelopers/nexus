# v1 parity fixture: `nexus_child_batch` for Grok

v1's behaviour, as data, for the Grok child-batch tool as fixed in main 1.0.72/1.0.73 (main `01058c7a5`): #2044
(the dispatcher), #2046 (served without a ceiling), #2051 (a child worker's `session/new` is the parent's, with the
McpServer `name` and `env`), #2054 (batches survive a driver restart and end with their real cause).

- `cases.json`: the fixture. Every output in it (each `text`, `isError`, `params`, `reason`, `sweptOldWorkers`) was
  answered by v1's own code, not written by hand.
- `generate_v1.py`: makes `cases.json` by running v1's `drivers/rpc` (`nexus_rpc.grok_batch`,
  `nexus_rpc.account_runtime`) over scripted steps, with scripted workers (as the v1 tests' injected executors), a fake
  clock starting at 1000.0, and the ledger in a temporary home. It is deterministic (two runs compare equal).
  Regenerate: `python3 -I generate_v1.py <main checkout>/drivers/rpc cases.json` (run on amd-2 with `mr31-build`).
- The behaviour test that replays it on v2: `tests/behaviour/v1-parity/child-batch/`.

All data is synthetic: invented task ids, labels, prompts, the AI `fixture-ai`, the conversation `conv-fixture-1`,
paths under `/tmp/nexus-fixture-*`.

## What is in `cases.json`

| Part | Count | What v1 does | Source (main `01058c7a5`, under `drivers/rpc/`) |
|---|---|---|---|
| `tool` | 1 | The tool's name, description and input schema, listed to a Grok AI alone | `nexus_rpc/tools.json:1312`, `nexus_rpc/project_tools.py:785-797`, `nexus_rpc/driver.py:1554` |
| `session_new.cases` | 3 | `session/new` params: `{"cwd", "mcpServers": [{"name": "nexus_project", "command", "args", "env": []}]}` for nc on the socket (macOS) and `nexus-sandbox dial` (Linux wall); `mcpServers: []` with no project tools. The parent's and a child worker's are built by one constructor, so they are equal | `nexus_rpc/account_runtime.py:88-94` (`mcp_spec`), `:97-104` (`acp_session_params`), `nexus_rpc/backends.py:2073-2075` (parent), `nexus_rpc/grok_batch.py:858-861` (child), `test_acp_session_params.py` |
| `session_new.refused_shape_2026_12_14` | 1 | The child entry before #2051 (`command`, `args` only), which Grok refused: `-32602` "Invalid params: data did not match any variant of untagged enum McpServer" | `nexus_rpc/account_runtime.py:101-103`, commit `f9cfc9c72` |
| `end_reasons` | 9 | The reason children are cancelled with when the turn or the kept host ends (`turn_end`, `host_end`) | `nexus_rpc/grok_batch.py:64-92` |
| `constants` | 6 | `LOST_RUNNING`, `LOST_QUEUED`, `LOST_NEXT`, 256 tasks a batch, 8000 result chars, depth 1 | `nexus_rpc/grok_batch.py:38-62` |
| `scenarios` | 7 (62 steps, 47 checked) | Below | |

Scenarios (each step is `call` (a `tools/call` of `nexus_child_batch` with `args`; checked: `isError` and the exact
`text`), `health` (the `Grok batch:` line nexus_health ends with), `started` (the workers started, in order),
`restart` (`sweptOldWorkers`), or an unchecked action: `finish`, `fail`, `tool_call`, `advance`, `spoil_ledger`):

1. `invalid-and-malformed-calls` — unknown or missing action ("Invalid action: expected submit, status, wait, results,
   or cancel."), submit with no tasks, 257 tasks, `limit` 0 or `true`; status, results and cancel of nothing; the
   health line. `grok_batch.py:1109-1115, 185-195, 1120-1128, 490-561, 563-576`.
2. `refused-at-submit` — a refused entry is listed `[refused]` with `reason=` and `next=`: duplicate id (in the batch:
   id `alpha#dup-1-2`; across batches: `alpha#dup-2-1`, quoting the existing one's state), empty prompt, blank id
   (`b1-t4`), an entry that is not an object (`b1-t5`); the good one starts. `grok_batch.py:202-305, 1132-1135`.
3. `lifecycle-refill-finished-and-refused-child` — `limit` 2 queues the third ("at concurrency limit (2/2)"); a tool
   call shows `[waiting]` with "running project_shell"; a finished child keeps its result and its slot refills; a
   child whose worker fails is `[refused]` with `reason=worker failed: <the worker's error>` and
   `next=inspect the error, check nexus_health, and resubmit with a new id if needed`; durations, throughput, results
   and the health line. `grok_batch.py:310-377, 1041-1077, 490-576`.
4. `cancel-keeps-finished` — cancel by task and by batch: the running child stopped ("1 running stopped"), the refill
   starts the next queued child, a finished result kept. `grok_batch.py:379-399, 1036-1039, 1152-1161`.
5. `driver-restart-finished-kept-running-lost` — the driver killed and started again on the same conversation: the
   finished task keeps its result, the refused one its reason; queued-then-promoted and running tasks are
   `[cancelled]` with `reason=lost: the nexus driver restarted while it ran; its child process ended with the old
   driver`, one never started `reason=lost: the nexus driver restarted before it started`, all with
   `next=resubmit with a new id if still needed`; the status and results say "Driver restart: 6 tasks restored from
   the saved ledger; 4 of them were queued or running and are lost (cancelled, reason lost: ...)"; the health line
   adds "restored after a driver restart (4 lost)"; the old workers are swept; ids and batch numbers go on (`b3`,
   a duplicate of a lost id refused). A second restart keeps it all. `grok_batch.py:59-62, 413-475, 963-991,
   578-582, 572-575`; `test_grok_batch.py:360-413`.
6. `driver-restart-ledger-unread` — saved state that is not the driver's private file (mode 0644) is not read: "Driver
   restart: the saved batch ledger was not read (its mode is 0644, not the driver's private 0600); tasks submitted
   before the restart are not known", "Tasks: none", health "saved ledger not read"; no sweep.
   `grok_batch.py:477-481, 678-708, 976-986`.
7. `driver-restart-ledger-not-json` — the same for saved state that is not JSON: "(not a batch ledger the driver wrote
   (not JSON))". `grok_batch.py:704-707`.

## v1 quirks, recorded as v1 says them

These are v1's real answers. Parity keeps them unless the port decides otherwise and says why.

- A submit's answer is the status filtered to the new batch: its `Effective capacity: A/C` and `Counts:` count that
  batch only, while `Throughput:` is computed over all tasks, so it can read "Throughput: 0 finished (20.0/min)"
  (scenario 5, the second submit). `grok_batch.py:498-509, 1134`.
- A cancelled task that never started shows no duration; one that started shows `(0.0s)` when cancelled at once.
- An unread ledger is not swept for the old driver's workers (`sweptOldWorkers: false`), unlike a read one.
  `grok_batch.py:976-990`.
- The restart note says "1 of them were queued or running" (no singular form).
- The `spoil_ledger` steps are v1's file-level faults (mode, not JSON). v2 may keep the batch state elsewhere; its
  binding spoils v2's own saved state the equivalent way, and the wording checked is the same.

## Current v1 at #2128

Run `child_batch_current_v1` alongside `v1_parity_child_batch` to compare current behavior with
the historical snapshot. Both use the executable `v1_parity_child_batch_test`, built with
`NEXUS_V1_PARITY_TESTS=ON`. The current run passes `--current-v1` and loads `current.json` in
addition to `cases.json`.

V1 commit `73f5e722be593105b259122f5c041f9faf5f77de` accepts more than 256 tasks in one
batch. Its published schema still advertises `tasks.maxItems = 256`. The snapshot preserves that
field. The current test requires the v2 tool to omit it so validating clients can submit the same
work v1 accepts. It compares the rest of the schema and the description exactly, including the
per-worker `effort` field.

The 257-task call runs in a fresh conversation to preserve the remaining empty-state checks.
A second conversation submits 1,500 tasks through the MCP broker, with 1,024 running and 476 queued.
Both check the full submit receipt, launch order, health line and automatic refill after the first
worker completes. The binding supplies a controlled clock and scripted workers. It uses a real
broker, runner and on-disk ledger. The separate `app_drivers_grok_batch` test exercises the worker
protocol, effort selection and refill of the entire queue.

Regenerate from this directory using Python 3.10 or later and a checkout of the pinned v1 commit.

```sh
python3 -I generate_current.py /path/to/pinned-v1/drivers/rpc current.json
```
