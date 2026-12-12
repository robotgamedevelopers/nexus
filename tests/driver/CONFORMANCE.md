# Driver conformance

For each PR and push to main, CI runs the two driver suites through one entry point. The workflow provides the same compiled helpers, Python environment and TypeScript output as before. From the repository root in those environments run

```sh
python3 .github/driver-conformance.py rpc
python3 .github/driver-conformance.py claude
```

Each invocation runs its entire existing suite once. The RPC suite uses the PR tier in python-tests.py. The Claude suite uses node-tests.sh with npm test. Both runners still reject failures and skips. Run `python3 -I .github/driver-conformance-test.py` to exercise the gate with synthetic output.

## What a pass establishes

The gate requires exactly one passing result for each named test. A removed, renamed or duplicated case fails the job even if other tests still pass.

Four of the 15 contracts use shared fixtures. The startup, slots, quota and health corpora require cases for Claude, Codex, Grok, Antigravity and Muse. Each driver checks its cases against the shared expectations. Only these four can catch a behavioral divergence against the same corpus. The startup test checks the RPC backend registry and the fake harness list. Adding a backend requires updating that list, the driver assignment and all four corpora.

For the other 11 contracts the gate checks passing test names only. The underlying tests still make their own assertions. The two drivers can disagree and both pass when their tests exercise different behavior.

| Contract | RPC case | Claude case |
|---|---|---|
| `bus_send` | A repeating timer requires server support | A turn the harness started can send outside an open Nexus turn |
| `wake` | The same seed produces the same wake trace | A send crossing a wake preserves turn order and yields one wake per batch |
| `stop_children` | Stopping a turn ends a tool command in its own process group | An interrupt stops a background agent |
| `goal` | Codex only, setting a goal and starting autonomous work without a prompt | Claude reports setting and clearing its goal |

The RPC stop, resume and steering tests iterate the harness list. The separate C++ protocol checks and nightly jobs keep their existing scope. Keep `t-mh-conformance` open for shared behavior checks, end-to-end stop latency, foreground check-ins, slow resume and heads-down coverage.
