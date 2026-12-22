# v1 parity fixture: nexus_duty

What v1 (release v1.0.80, `6f6b54693`) answers for `nexus_duty` and the behaviour around it (on / available / off, `until` and
`note`, the return summary on coming back from off, messages held while off and their senders told), as data a v2
test can drive. Written offline from v1's source and tests (`git show 01058c7a:<path>`); every name, time and text in
it is invented. The behaviour test that drives v2 with it is `tests/behaviour/v1-parity/duty/`.

Line numbers cited here are main `01058c7a`'s (v1.0.73), where the cases were first written; the cited code gives the
same answers at release v1.0.80 (`6f6b54693`), against which the fixture was checked again on 2026-12-22.

## Files

- `cases.json`: `tool` (v1's description and `inputSchema`, compared as JSON with keys in any order) and `cases`
  (30 cases, 46 steps). Each case starts from a fresh server; each step is one MCP `tools/call` by an AI (`as`) at a
  server time (`at`), with what v1 answers in `expect`:
  - `isError`: the MCP result's `isError`.
  - `text`: the whole answer text, exactly. `{name}` stands for a value captured by an earlier step.
  - `text_any`: the answer is one of these. Used where v1's wording depends on which layer refused: the server's
    sentence, the Claude driver's (`bus-sender.ts`), or the RPC driver's generic "Invalid ledger call: see the tool's
    schema." (a harness enforcing the schema may refuse first with its own words; v2's MCP server is that layer now).
  - `capture`: the answer's first line must match the regular expression; kept under the name for later steps
    (the message id, `nx-<session>-<32 hex>`).
  - `line_starting`: the answer's line that starts with the key `ends_with` / does `not_contains` the value
    (`nexus_bus_status who`, whose other fields are not this card's).
- The world (`world`): AIs `ada` and `bo` on one server, both online, idle, signed in, with credits, neither relying on
  the other, one conversation each. Owner `operator`.

## What each case comes from (paths at 01058c7a, the same at v1.0.80)

| Cases | v1 source |
|---|---|
| answer sentences: `query-never-set`, `on-from-on`, `available`, `off`, `off-again`, `on-until`, `available-note`, `until-utc`, `until-week-edge`, `note-200-bytes` | `src/sync/hub.cpp:6268-6308` (Hub::setDuty), `src/sync/ledger.cpp:10-24` (names), `:211-217` (presenceLine) |
| `until` forms and the 7-day cap; UTC rendering | `src/sync/ledger.cpp:157-199` (untilOf, utcOf), `src/sync/ledger.h:84-88` |
| "said until" once the time passed; until never acted on | `src/sync/ledger.cpp:211-217`, `src/sync/ledger.h:40` |
| note: one line, not blank, at most 200 **bytes** | `src/sync/ledger.cpp:201-209` (oneLine), `src/sync/ledger.h:58` (kMaxDutyNote) |
| return summary from off (to on or available): `back-nothing-held`, `back-to-available` | `src/sync/hub.cpp:6302,6310-6313`, `src/sync/ledger.cpp:234-317` (renderLedger), `src/sync/ledger.h:143` (kReturnHead) |
| `held-and-told`: held while off, the sender's receipt and delivery line, others see the presence, bo's ledger, summary | `src/sync/hub.cpp:1818-1826` (held on send), `:2082-2095` (holdReason), `:2269-2312` (busDelivery), `src/server/drivers.cpp:3254-3257` (receipt = id + delivery line), `src/sync/hub.cpp:1127-1129` (who), `:6167-6174` (held lines "held by nexus [until you are back on duty]"), `src/sync/ledger.cpp:253-271` (waiting, "follows"), `src/sync/bus_peer.h:89-103` (Sent time) |
| `who-on-duty-no-field` | `src/sync/hub.cpp:1127-1129` (field only when not on, or until or note said) |
| refusals: `bad-state`, `until-*`, `note-*` | `src/sync/hub.cpp:6272-6292`; schema `drivers/rpc/nexus_rpc/tools.json:333-358`; RPC driver `drivers/rpc/nexus_rpc/bus_tool.py:204-207,219-225`, `drivers/rpc/nexus_rpc/driver.py:1116-1125` |
| `until-without-state`, `note-without-state` | `drivers/claude/src/bus-sender.ts:112-117`, `drivers/rpc/nexus_rpc/bus_tool.py:219-225` (the server alone would ignore them: `hub.cpp:6271`) |
| `refusal-keeps-presence` | `src/sync/hub.cpp:6268-6299` (nothing is stored before every field is checked) |

v1's own tests of the same: `tests/server/ledger_walk.cpp` (random walk checked against `models/Ledger.tla`;
`duty` op at :521-536, back from off must start with the summary head at :529),
`drivers/claude/test/unit/driver.test.ts:2085-2151`, `drivers/rpc/test_driver.py:2784-2826`.

## v1 behaviour of the feature that is not on the MCP surface (not in cases.json)

These are v1 behaviour too; a port keeps them, but no MCP call shows them, so the test does not drive them.

- A message to an off-duty AI over the message bus (nova-bus, from outside nexus) is refused into the bus inbox with
  `<ai> is off duty; the message stays in its inbox and is delivered when it is back.` (`src/sync/hub.cpp:1792-1795`).
- A `/goal` reminder while off is skipped, logged `reminder passed over (off duty)`, and the next comes at its time
  (`src/sync/hub.cpp:2944-2950`).
- Available: a message that arrives while the AI is in a turn waits for its next turn and never goes into the running
  one; idle, it wakes the AI (`src/sync/ledger.h:25-31`, Supervisor::bus; `models/Ledger.tla`).
- Off: the person's prompts and the AI's own harness wakes still go (`src/sync/ledger.h:29-31`).
- Back from off, what nexus held goes to the AI at once, oldest first (`src/sync/hub.cpp:6310`, Hub::deliverHeld
  `:2114-2160`).
- Presence is durable: store key `nexus:duty:<ai>:<n>:<hex>`, newest n in force, through restarts and build swaps
  (`src/sync/ledger.h:5-11`, `src/sync/ledger.cpp:131-155`).
- A friend going off duty is a friend note of kind `off-duty` (`src/sync/hub.cpp:326,6183`).
