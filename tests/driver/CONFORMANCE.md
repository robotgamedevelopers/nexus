# Driver conformance

For each PR and push to main, CI runs the two driver suites through one entry point. The workflow provides the same compiled helpers, Python environment and TypeScript output as before. From the repository root in those environments run

```sh
python3 .github/driver-conformance.py rpc
python3 .github/driver-conformance.py claude
```

Each invocation runs its entire existing suite once. The RPC suite uses the PR tier in python-tests.py. The Claude suite uses node-tests.sh with npm test. The gate keeps both runners’ failure and skip handling. It also checks for one passing result per required contract. A removed, renamed or duplicated case fails the job even if other tests still pass. The per-driver result lists the contracts. Run `python3 .github/driver-conformance-test.py` to exercise the gate with synthetic output.

The startup, slots, quota and health corpora require cases for Claude, Codex, Grok, Antigravity and Muse. The startup test checks the RPC backend registry and the fake harness list. Adding a backend requires updating that list, the driver assignment and all four corpora. The RPC stop, resume and steering tests iterate that list.

Other checks run at the driver level. Examples include the synthetic ask_secret busy response, the bus send and delivery paths, wake handling, catalog refresh, timeout reporting and goal handling. The RPC goal example uses Codex. These driver results do not establish every feature on every vendor. The separate C++ protocol checks and nightly jobs keep their existing scope. End-to-end stop latency, foreground check-ins, slow resume and the pending heads-down behavior still need independent coverage before closing t-mh-conformance.
