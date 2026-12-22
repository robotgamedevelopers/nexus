# v1 parity: the boot gate (roadmap row 2.3, t-sp-boot-gate)

Row 2.3: Grok, Antigravity and Muse wait for their session id before the first prompt, and history replayed on a session load is dropped. Audit 02 F-H2 and F-M3.

What the person sees without it: the first prompt to one of these AIs goes out before the vendor's program has said which session it opened, and is refused or lands in no session; and when an old session is loaded, the vendor replays its whole history and v2 shows it again as the new turn's reply.

`boot_gate_test.cpp` drives v2's real `DriverSessionManager` over `MockProcessHost` stand-ins that answer in order, as a vendor CLI does. It has no recorded fixture: v1.0.80's behaviour is stated below and in the test, with file and line. It is marked `v1-parity-expected-fail`; the count of checks that pass today is in `../expected-fail.tsv`.

## v1.0.80

v1's rpc driver (`drivers/rpc/nexus_rpc/`) runs one turn at a time. The first turn on a new vendor process boots it inside the turn: each step is an awaited JSON-RPC call, and the prompt is written only after the last one has answered. Later turns on the same process skip the boot (`PROMPTS`, backends.py:3133).

| | Grok and Antigravity (ACP), `backends.py acp()` 2176-2299 | Muse, `muse()` 2855-2913 | Codex, `codex()` 1728-1792 | Claude, `drivers/claude/src/main.ts` |
|---|---|---|---|---|
| Handshake | `initialize` (2178); Grok `authenticate` cached_token (2189); then `session/new`, or `session/load` with `sessionId` (2218-2225, through `session()` 578-590) | `initialize`, `initialized` (2858-2862); then `session/start`, or `session/resume` (2880-2887) | `initialize`, `initialized`, `account/read` (1730-1738); then `thread/start`, or `thread/resume` (1763-1771) | none: the prompt stream is handed to the SDK's `query()` (184-196) |
| Which answer carries the id | new: `result.sessionId`; load: none, the id loaded (`result.get("sessionId") or turn.resume`, 2256) | `result.session.sessionId` (2888); the recorded Muse 1.4.25 session object names it `sessionId` (`drivers/rpc/fixtures/muse-1.4.25-steer-wait.json`) | `result.thread.id` (1780) | nexus picks it for a new conversation (`sessionId`, 195), or `resume` (196) |
| Where the first prompt waits | in the turn, behind the awaited calls; written by `acp_prompt` (2299) | behind them; `muse_prompt` (2913) | behind them; `codex_prompt` (1792) | does not wait |
| How long | each call 45 s (`Rpc._call`, driver.py:518, `timeout=45`) | same | same | n/a |
| The id never comes | the turn ends with the harness error "The harness failed to start or returned an invalid or late RPC response (no answer to session/new within 45 s)." (driver.py:1888-1899, the call named at 1893-1897; tested by `test_a_harness_late_or_not_started_is_said_as_before`, test_driver.py:4050) | same | same | n/a |
| The program dies during boot | "The harness closed its RPC stream." (driver.py:386) and how it ended: exit status or signal, its last event, its stderr's end (1860-1863, `harness_ended` 2017-2056) | same | same | n/a |
| After the failure | the server takes the turn's error, marks the session errored and recovers it (src/server/supervisor.cpp:1374-1388; `recover` 2679-2701) | same | same | n/a |
| Replayed history on a load | `session/load` replays the conversation as notifications before its answer. Each goes to `capture_replay`, which keeps only Grok's `_x.ai/models/update` and drops the rest as it comes (2195-2202, PR #506), and anything buffered is cleared after (2240). Tested by `test_primary_conversation_and_driver_restart` (test_driver.py:576) against a fake that replays 5000 (fake_harness.py:354-360). | Muse is asked not to replay: `session/resume` with `excludeItems: true` and `missingInputAssets: "report"` (2873, 2883); the turn reads only its own session and turn (`muse_turn` 2916, its session filter at 2935). `test_context_survives_a_stop` (test_driver.py:1893-1925) names `session/resume` | `thread/resume` with `excludeTurns: true` (1766-1769) | the SDK's own |

The v1 server also has a start gate of its own, for the rpc driver process rather than the vendor: `Phase::Starting` until the driver's hello, 10 s (src/server/supervisor.h:79, supervisor.cpp:1250-1275, 2004-2006). v2 has no separate driver process, so that gate and the vendor's boot are the same thing in v2.

## v2 today (a172a85b1)

- `start_driver` (app/drivers/sessions.cpp:1181-1204) gives only Codex a boot state (`Runtime::CodexBoot`, sessions.h:351-355). For Grok, Antigravity and Muse it writes `initialize` and the session open back to back (1190-1203) and returns with the driver called ready.
- `open_turn_internal` queues a prompt only while `codex_boot != Ready` (1320-1328). For the other three it writes the turn at once with `rt.snap.vendor_session_id`, which is empty on a new conversation (F-H2), and on a load is the stored id, written before the load has answered (F-M3).
- The boot answers are read only for Codex (`advance_codex_boot`, 1229-1270, from `poll_session` 2480-2485 and `feed_raw_chunk` 2943-2948); its deadline is 30 s a step (`kCodexBootStepTimeoutMs`, 21; checked at 2503-2509), where v1 gives each call 45 s; and its exit during boot is named (2551-2553). The other three have no deadline and no named boot failure.
- The id. `feed_vendor_line` takes `result.sessionId` from any answer, not only the open's (adapters.cpp:2682-2684). For Muse it reads `result.session.id` (2692-2696); v1 reads `result.session.sessionId`, so a Muse id is never bound. An ACP `session/load` answer carries no id, and after a driver restart the adapter is new (`reset_dead_driver`, sessions.cpp:2664) and only Codex's is given the stored id back (`configure_adapter_context`, 668-669): a loaded Grok or Antigravity session runs with the adapter's `vendor_sid_` empty, so Antigravity's own-session filter (adapters.cpp:2910-2915) is off and Grok's child binding (3311-3333) never matches.
- The load request. Muse resumes with `session/start` and a `sessionId` (1944-1949), not `session/resume` with `excludeItems`. Codex's `thread/resume` has no `excludeTurns` (1938-1941).
- Replay. Nothing drops it. A replayed `agent_message_chunk` lands in the open turn as its reply text (3218-3231); a replayed `tool_call` of kind `subagent` starts a child whether or not a turn is open (3241-3243); Muse's replayed `item/started` of a sub-agent does the same (3359-3395); and Grok's `subagent_finished` with no turn open emits a Wake (3343-3348), which would open a turn by itself once the prompt is held back but the replay is not dropped.
- /restart (row 2.9, branch `rowan/v2-restart-walk`, restart.cpp `classify_fresh`): a fresh driver of any harness but Codex is called ready on its first line of output. With a boot state for every harness, ready means its session id has come, and that special case goes.

## The checks (81 in all)

For each of Grok, Antigravity, Muse and Codex:

- `prompt-waits-for-id` (6): the prompt is accepted while booting; no prompt line is written before the session-open answer; it is written exactly once after it; it names the id the harness answered; that id is the session's `vendor_session_id`; one turn, ending without error. Catches F-H2 and the Muse id field.
- `boot-never-completes` (4): still waiting at 44 s; an error recorded after 45 s; the driver not left ready; the prompt kept (still queued, or in the transcript with the turn's error). Catches a boot with no deadline, and a deadline other than v1's.
- `dies-during-boot` (4): no prompt line written to the booting harness; an error recorded; the driver called ended; the prompt kept.
- `load-replay-dropped` (6): the load request is v1's (`session/load` of the stored id; Muse `session/resume` with `excludeItems`; Codex `thread/resume` with `excludeTurns`); no prompt line before the load's answer; once the replay and the answer are read, nothing of the replay is shown and no child is counted; one turn for one prompt; the reply shown is only the new one (Muse: v2 shows no Muse reply text at all, outside this row, so only the replay's absence). Catches F-M3, phantom children and phantom wakes from a replay.

And Claude once, for contrast (1): its prompt is written at once. A gate that also held Claude back would fail it.

## The model (AppDrivers.tla), in words

Today AppDrivers.tla has no boot at all: `driverAlive` goes TRUE at StartDriver and a turn may open in the same step. AppRestart.tla on `rowan/v2-restart-walk` has a `boot` field per tab (`ready`, `init`, `thread`) for Codex only, with the known defect `ReadyAtFork` for every other harness.

The delta:

- A variable `boot[s]`, the code's `Runtime` boot state per session, over `{"ready", "init", "open", "load"}`: `init` until `initialize` answers (Codex then writes `initialized`), `open` while `session/new`, `session/start` or `thread/start` is unanswered, `load` while `session/load`, `session/resume` or `thread/resume` is. A constant `Kind[s]` in `{"claude", "codex", "acp", "muse"}`. StartDriver sets `boot[s]` to `"ready"` for `claude` and `"init"` for the other three kinds.
- Actions BootOk (init to open or load; open or load to ready, binding the id), BootErr and BootTimeout (the step's deadline passes in the walk's own clock: a failure with the session marked down and the queue kept), and Replay (a notification read while `boot[s] = "load"`, which changes nothing the person sees: no text, no child, no turn).
- OpenTurn is enabled only when `boot[s] = "ready"`. A prompt submitted while booting goes to `q[s]`, and Drain gives it when the boot ends.
- Invariants: `PromptCarriesSid`: every turn written names a non-empty session id, which is the one the boot bound. `NothingFromReplay`: no reply text, child or wake is recorded while `boot[s] = "load"`. `BootEnds`: a boot that is not ready by its deadline has failed (with the clock at capacity 3 or 4, as the code's own).
- Reversed witnesses: `WAppDriversPromptBeforeSid` (OpenTurn enabled whatever `boot[s]` is: `PromptCarriesSid` must be violated) and `WAppDriversReplayShown` (Replay appends text to the open turn: `NothingFromReplay` must be violated).
- The trace walk (`drivers_walk.cpp`) gains the vendor's boot answers, a held answer, a replay, an exit and a passed deadline as steps over the real manager, recording `boot[s]` after each, as it records the rest.

The same change belongs in AppRestart.tla: its `boot` field generalised the same way, which retires `ReadyAtFork`.
