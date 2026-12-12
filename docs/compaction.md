# Compaction

An AI's harness compacts its context when the conversation grows too long for it: it replaces what it holds with a
summary and carries on. Before this, Nexus showed nothing. One of Stella's Codex threads compacted six times in a day,
and after two of them she introduced herself again, with no sign in her transcript of why. Glenn, 2026-12-01: "I don't
recall ever seeing 'Compacting...' in any AI sessions inside nexus. Perhaps we should be aware of this?", "Can we have
compacting as a green bubble?", "bold white text", "a new color -- not used yet." Changed 2026-12-04 (Glenn): "I think the compacting should be the same light blue color with white text", "not green", "it's \"the ai\"": the switch bubble's light blue (`#1479b0`, outline `#5cb4ef`), blue being the AI's colour.

## What the person sees

- **While the harness compacts**, one light blue bubble at the foot of that AI's transcript, in bold white:
  **Compacting…**. It shows in hide mode too.
- **When it ends**, the same bubble, in the same place, reads **Compacted**. That bubble stays in the transcript as
  the history of where the context was cut.
- **A failed compaction** shows nothing. The server log names it.
- **Two compactions in a row**, with nothing shown between them, are one bubble. It reads "Compacting…" again while
  the second runs, then "Compacted". They never stack.
- **Nexus's own `/compact`** writes nothing into the conversation (changed 2026-12-04 under the owner's ruling "remove
  arll these, log only."): the server log says it, and the AI is told at its next turn, in its return summary.
- **"Compacting…" never outlives its turn, its driver, its harness process or the server.** If any of them ends before
  the harness says the compaction ended, the bubble goes, nothing is stored, and the server log says why.

The colours are the switch bubble's, the AI's light blue (Glenn, 2026-12-04: "it's \"the ai\""): `#1479b0` for the fill
(white on it is 4.8:1, past WCAG AA) and `#5cb4ef` for the thin outline. It shares the AI's colour on purpose; orange is
the human's. The colours and both lines of words are policy:
`transcript_style.compaction` (docs/policy.md).

It needs nothing beyond a plain install: no nova tools, no bus, and an AI with no name of its own gets it the same way.

## How it works

1. **The driver** writes `{"kind":"compaction","phase":"start"}` when its harness starts compacting, and
   `{"kind":"compaction","phase":"end","ok":true}` (or `false`) when it ends (docs/driver-protocol.md, "Compaction").
   A server from before this skips both lines (sequence rule 8).
2. **The supervisor** (src/server/supervisor.cpp) holds `compacting` in memory. A second start while one is open is the
   same compaction. An end that is ok first stores the AI's text gathered so far, then one Notice entry marked
   `compaction`. A failed end stores nothing and writes a line to the server log. The turn's end
   (`Supervisor::close`), the driver being ended (`endQuietly`) and the driver's exit (`exited`) each clear an open
   compaction, with a line in the server log. A swap does not carry it.
3. **The hub** (src/sync/hub.cpp) holds the flag per session in memory, never as an entry, and sends it as
   `SessionChange.compacting`. A server that starts again holds none. The entry crosses as
   `EntryChange.compaction` and is stored in the entry's tail (docs/formats.md).
4. **The window** (src/view.cpp) draws the "Compacting…" bubble at the foot while the session's flag is set, and draws
   each entry marked `compaction` as the light blue "Compacted" bubble. When the last thing shown is already a compaction,
   that bubble reads "Compacting…" instead of a second one being drawn.

`models/Compaction.tla` states the rules and TLC checks them: at most one compaction open per session (AtMostOne); a
start is followed by its end, or cleared by the end of its turn, driver or server (NeverStuck); exactly one entry per
compaction that ended ok, none for a start or a failed end (OneEntryPerCompaction); and never two bubbles stacked at
the foot (OneBubble). Each rule has a reversed witness in `models/witnesses/WCompaction*.cfg`. The supervisor's random
walk (`tests/server/compaction_walk.cpp`) writes traces that TLC checks are behaviours of the spec
(`models/CompactionTrace.tla`). A walk that never clears a compaction is rejected.

## Per harness

| harness | reports compaction? | wire form established how |
|---|---|---|
| Claude | yes | From the vendor's own types and code, with no session run. `@anthropic-ai/claude-agent-sdk` 0.3.322 `sdk.d.ts`: `SDKStatusMessage` `{type: "system", subtype: "status", status: "compacting" \| "requesting" \| null, compact_result?: "success" \| "failed", compact_error?}` and `SDKCompactBoundaryMessage` `{subtype: "compact_boundary", compact_metadata}`. The bundled Claude Code 2.1.322 binary's strings show the order: status `"compacting"` at the start, again every 30 s while it runs, then `null` with `compact_result`. One path ends with `null` and no result: the driver counts that as compacted only when a `compact_boundary` came in between. Claude Code also compacts an idle conversation (its `idleCompaction` setting), and that is reported too. |
| Codex | yes | From `codex app-server generate-ts` (codex-cli 0.153.4 installed; generating the schema runs no session). The thread item `{type: "contextCompaction", id}` arrives in `item/started` and `item/completed`, the same notifications as every other item. The rpc driver reads them on the root thread only. The deprecated `thread/compacted` notification is not used. A compaction that fails has no item of its own in the schema, so Codex's end is always ok. |
| Muse | MSP v1 | A root turn's `compaction` item starts with `item/started` and ends with `item/completed` for the same item. Only status `completed` with outcome `compacted` records a cut. A no-op, failure, cancellation or unknown outcome clears the bubble. |
| Grok | Direct ACP | `_x.ai/session_notification` on the current session, with a live event ID and `update.sessionUpdate` of `auto_compact_started`, then `auto_compact_completed` with a nonnegative integer `tokens_after`. Failure and cancellation clear the open bubble. |
| Antigravity | open | The ACP fixtures have no compaction signal. Record an actual change of context on that stream before adding an adapter. A falling token count, a command listing and a message mentioning compaction are insufficient. |

### Evidence for the RPC readers

The reduced inputs in `drivers/rpc/fixtures/compaction.json` are synthetic. They preserve the fields read by
the driver and contain no session content. For Muse, the [generated MSP v1 schema](https://github.com/BrokkAi/muse-acp/blob/a19254d4aa8219c6d77e591c743c0d403326b43b/tests/protocol/stable/msp.schema.json)
defines Item and CompactionOutcome. Its [hand-authored example](https://github.com/BrokkAi/muse-acp/blob/a19254d4aa8219c6d77e591c743c0d403326b43b/tests/protocol/transcripts/compact-command-round-trip/transcript.ndjson#L8-L9)
pairs those two notifications. Muse runs MSP in this driver.

For Grok, the [direct ACP wire description](https://github.com/murray17/rovai-ai/blob/7e0844d219fc4f7c4ba2de43de274803d8b48b31/docs/versions/v1.28/model-context-change-grok-native-rules.md)
documents the start/completion observation and the completion envelope. The [0.2.118 qualification](https://github.com/murray17/rovai-ai/blob/7e0844d219fc4f7c4ba2de43de274803d8b48b31/qualification/runtime-platform/macos-arm64-grok-build-v1.json)
checks the event ID, session and replay exclusion. Grok 1.0.92 retains all four event names. The two
negative event names are tested as synthetic cancellations. Capture the installed versions to verify emission
and identify any changed fields. The driver ignores a terminal event without a start and stores no summary.

`drivers/rpc/test_compaction.py` exercises the live turn handlers. `models/DriverCompaction.tla` covers
pairing within a stream. Its trace check runs the MSP reader through repeated starts, out-of-order
ends and consecutive items. Counting a failed end as success must violate `TraceMatches`.
