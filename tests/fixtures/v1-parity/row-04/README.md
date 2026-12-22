# v1 parity fixture: PORTS row 4

Row 4 of PORTS.md: v1.0.72, PR #1745 (main `924d16db9`, read at main `01058c7a`; answers
checked again at release v1.0.80, `6f6b54693`). Grok and Muse terminal provider
throttles stay out of automatic recovery. Quota is told apart from capacity, and each limit is logged once. The v2
home is `app/drivers/adapters.cpp` and `app/drivers/sessions.cpp`.

## Files

- `cases.json` has 48 cases. Each case names a harness and gives the vendor's stdout lines in order: JSON-RPC
  notifications, then the prompt request's answer (`id` 3, a placeholder; v1 ignores it). It also gives v1's
  outcome in `expect`:
  - `code` is `rate-limit`, `harness`, `usage-limit`, or `ok` (the turn completed).
  - `cause` is v1's exact wording for a rate limit: `The <provider> provider reported a rate limit or overload.`
    (`drivers/rpc/nexus_rpc/backends.py:104`).
  - `reply` is the reply text v1 showed. An empty string means none: v1 shows no throttle diagnostic as the AI's
    words.

  Counts: 21 rate-limit, 18 harness, 7 ok, 2 usage-limit. By harness: Muse 17, Grok 13, Antigravity 13, Codex 5.
  The data is synthetic: invented ids and session names, with no account, credential or host in it.
- `gen_cases.py` writes `cases.json`: `python3 -I gen_cases.py > cases.json`.
- `validate_v1.py` replays `cases.json` through v1's own `drivers/rpc` code, the same way
  `drivers/rpc/test_throttle.py:test_provider_limits` does: `python3 -I validate_v1.py <main>/drivers/rpc cases.json`.
  - On amd-2 against `01058c7a`, all 48 cases matched v1. On hulk against v1.0.80 (2026-12-22), all 48 matched again,
    and `gen_cases.py` wrote `cases.json` byte for byte the same.
  - Against `924d16db9^` (v1 before #1745), only 27 of 48 matched. The 21 failures are every rate-limit case: 15 come
    out as `harness`, and 6 (5 Codex, Grok `global_rate_limit`) were already `rate-limit` with the old cause wording. So the fixture tells the PR apart.

## Where each case comes from (main 01058c7a, the same at v1.0.80)

| Cases | v1 test | v1 source |
|---|---|---|
| 14 (Codex overloaded, the 4 Grok kinds, Grok prompt completion and prompt result, Muse after 429, 503 and 529, and the 4 Antigravity gateway, capacity and executor cases) | `drivers/rpc/fixtures/throttle.json` (all 14 rows), `test_throttle.py:23` | `backends.py:134` `turn_throttle`, `:108` `grok_completion_limit` (called at `:2424` and `:2581`), `:120` `antigravity_throttle`, `:2369` (executor text), `:2749-2798` (Muse `last_retry`), `driver.py:418` |
| Codex HTTP 429, 503 and 529 details, `rateLimitExceeded`; Grok `overloaded`; Muse `turn/start` `overloaded`; Grok completion `api`, `serialization`, `idle_timeout` and `max_tokens_truncation`; Antigravity `RESOURCE_EXHAUSTED_OTHER` and `-32603` with `data` `RESOURCE_EXHAUSTED` | `test_throttle.py:54` | `backends.py:134-157` |
| Antigravity per-model quota (2), plus `GEMINI_ENTERPRISE_USER_QUOTA_EXHAUSTED` and `STOP_REASON_QUOTA_EXHAUSTED` as `data.reason` and as gateway text (4) | `test_throttle.py:66`, `:73` | `backends.py:120-131`, `:160` `turn_quota` |
| A reply that names `RESOURCE_EXHAUSTED` is reply text | `test_throttle.py:81` | `backends.py:134` ("never words in an assistant reply") |
| Muse: only the latest retry of this session and turn counts (6) | `test_throttle.py:90` | `backends.py:2749-2798` |
| Muse: item progress and token usage clear the retry status, and unrelated progress does not (6); a vendor retry can succeed (1) | `test_throttle.py:130-163` | `backends.py:2765-2781` |
| Grok: only this session's completion notice counts, and `usage_limit_reached` is a usage limit | `test_throttle.py:166` | `backends.py:99`, `:108`, `:2424` |

The rules the cases encode are in `docs/driver-protocol.md:412`, the `rate-limit` row:

- The server does not try the turn again and owes no recovery: one log line, a red cursor, and the AI waits for the
  person's next prompt.
- The provider-specific triggers are the ones listed in that row.
- Quota is told apart from capacity: Antigravity's per-model quota counts as neither, and Muse `tierLimit` counts as
  usage.

## Not in `cases.json` (no v2 A8 surface for it)

v1 logs one line per limit, and never logs "session broken" for one (`src/server/drivers.cpp:2145`):

    provider rate limit (no automatic retry): <text> [rate-limit: <cause>]

`tests/server/notes_test.cpp:3271` (`throttleRoundTrip`) checks that the line appears exactly once, together with one
send and no recovery due 600 s later. v2's `app/drivers` has no log sink, so this line belongs to the engine's log
(Stella's lane). The session test checks the send and restart half.
