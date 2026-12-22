# v1 parity fixture, PORTS row 11: Grok "Internal error" on used-up billing is out of credits

v1: release v1.0.80 (`6f6b54693`; lines at main `01058c7a`), PR #1037 (commit `b0b6a26c8`, "Grok: a prompt refused as Internal error on used-up billing is out
of credits"), shipped in v1.0.23. v2 home (PORTS row 11): `app/drivers/adapters.cpp`, Grok.

All data here is synthetic: invented times, an invented `example.invalid` address and an invented token-like run. No
account, credential or live harness output.

## The behaviour

Grok 1.0.100 refuses a prompt on an account whose included credits are used up with only a JSON-RPC
`-32603 "Internal error"`, with no typed limit. v1 asks Grok's own billing (`_x.ai/billing`) whether that is what happened:

- The included credits are used up (`config.creditUsagePercent >= 100` over a valid `config.currentPeriod`) and
  `on_demand_enabled` is not JSON `true`: the turn ends as one `usage-limit` error. Its `resets_at` is the period's
  end in Unix seconds, so the "Out of credits" bubble shows, not a recovery.
- Otherwise (credits left, on-demand billing on, or a billing answer with no reading), the refusal stays as it was:
  a `harness` error with the plain red cursor. No cause is made up.
- Only an untyped refusal of `session/prompt` is judged. A typed quota or throttle refusal keeps its own path, and a
  refusal of any other request (for example `session/new`) is left alone.
- The billing answer read at the turn's start counts. If it did not say "used up", v1 queries `_x.ai/billing` once more,
  and only once until a turn is answered with no error, so never in a loop.
- The refusal's code, words and data go to the server log in one line, with each address and each run of 24 or more
  token characters redacted (`redaction.json`).

## Files

- `cases.json`: 14 cases, each a billing answer, then a refusal, then the expected error code and `resets_at`. Each
  runs twice on one session.
- `redaction.json`: 7 cases of v1's `redacted()` log text. These are log-only and are not driven by the v2 test.

## Sources (all at `01058c7a`, the same at v1.0.80)

| What | Where |
|---|---|
| Judge a refused `session/prompt` on Grok | `drivers/rpc/nexus_rpc/driver.py:1680-1681` |
| `Turn.grok_refused`: log, query once, decide | `drivers/rpc/nexus_rpc/driver.py:1219-1236` |
| `Turn.ask_reset`: one query, until a turn is answered with no error | `drivers/rpc/nexus_rpc/driver.py:1201-1217` |
| Untyped refusal becomes `harness`, carrying its method and RPC code | `drivers/rpc/nexus_rpc/driver.py:388-430` |
| `refused()` cause wording | `drivers/rpc/nexus_rpc/driver.py:233-237` |
| `redacted()` | `drivers/rpc/nexus_rpc/driver.py:222-230` |
| `grok_quota`: used >= 100, period's end, `on_demand_enabled is not True` | `drivers/rpc/nexus_rpc/backends.py:663-686` |
| `_instant`: RFC 3339, or seconds, or milliseconds above 1e11 | `drivers/rpc/nexus_rpc/backends.py:610-621` |
| `usage_limit()` cause wording | `drivers/rpc/nexus_rpc/backends.py:42-44` |
| v1 test (cases used up, on-demand, credits left, no reading, second turn, log redaction) | `drivers/rpc/test_driver.py:1581-1626` |
| Fake Grok's default billing answer (37.4 % used, weekly period) | `drivers/rpc/fake_harness.py:275-283` |
| The rule in AGENTS.md ("Grok 1.0.100 refuses a prompt...") | `AGENTS.md:174` |

The cases beyond v1's own four (over 100, just under, on-demand missing or a string, a boolean percent, a reversed
period, milliseconds, a monthly period, other refusal words, a refusal that is not of the prompt) each follow from the
`backends.py` and `driver.py` lines named in their `source`.

## Not driven by the v2 behaviour test

- The query count (one `_x.ai/billing` query on a refusal the start read did not explain, then none until a good
  turn). At the adapter level v2 has no request for `_x.ai/billing`. A port that adds one should assert v1's counts:
  1 per turn when used up was read at the start, and 2 otherwise, with +1 on a second refused turn
  (`test_driver.py:1610-1616`).
- The redacted log line (`redaction.json`).
