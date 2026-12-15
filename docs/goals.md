# Session goals

Type `/goal <objective>` in the AI’s tab to set a goal for that session. Use `/goal` to see the whole objective and `/goal clear` to clear it. To stop work already in progress, use Command–Escape. Clearing the goal alone leaves the current turn running.

Claude, Codex and Grok manage goals in the harness. For a session using text reminders, nexus sends the objective immediately and repeats it every five minutes. A replacement objective resets that interval. Command–Delete clears the goal along with the composer and held message.

The person's stop (Command–Escape, `/stop`, `/stop all`, the last tab closed) stops the goal too (Glenn, 2026-12-10: "It
means stop everything. The only thing not done is clearing the context."): a goal is standing work that keeps the AI
going. Nexus shows none and sends no reminder; a native goal is cleared in the harness by its own `/goal clear` (Codex's
marked as a goal command, Claude's and Grok's as the typed prompt), recorded by the stop and sent right before the
person's next prompt, as its own command, once the AI is no longer stopped: never while it is stopped (no turn opens for
it, and the pip goes grey), never ahead of another AI's message or a wake; what the harness says of it is no reply, and
a restart keeps it pending (`kPendingGoalClear`; the coordinator, 2026-12-10). The transcript keeps the record that a
goal was set, and the person can set it again (docs/coming-back.md, "The blank slate").

## Per harness

Each answer was read from the harness nexus runs, never guessed (2026-12-02, the Studio's installed builds):

| harness | build | native goal | how it was read | what nexus does |
|---|---|---|---|---|
| Claude Code | 2.1.322 (claude-agent-sdk 0.3.322) | yes: `/goal <condition>`, `/goal clear`; runs in a non-interactive session (`supportsNonInteractive`); a separate check after each turn keeps Claude working until the condition is met | the bundled `claude` binary: the command's definition, its answers ("Goal set: ...", "Goal cleared: ...", "No goal set", its refusals), and the SDK's `active_goal` message (`sdk.d.ts`) | native: sends `/goal <text>` or `/goal clear` as the prompt (or into the running turn); the Claude driver reports Claude's answer as a `goal` line (docs/driver-protocol.md) |
| Codex | 0.167.2 | yes | installed app-server over stdio, [recorded exchange](../drivers/rpc/fixtures/codex-0.167.2-goal.json) | the RPC driver reads the thread’s goal when attaching, sets or clears it through `thread/goal/set` and `thread/goal/clear`, and follows Codex’s own goal turns. A confirmed active objective appears in the bar. A cleared, paused, blocked, limited or completed goal removes it. |
| Grok | 1.0.92 | yes: `/goal <objective>` is an ACP `session/prompt`. State is only `_x.ai/session_notification` `goal_updated` (`objective`, `status`, `phase`, `last_event`, `tokens_used`). `active` and `user_paused` hold the objective; `cleared` and `complete` clear it; `budget_limited` leaves it held. `/goal status` is text and sends no `goal_updated`. A pause typed while a goal runs waits until `session/cancel`, which reports `user_paused` | ACP recordings `drivers/rpc/fixtures/grok-1.0.92-goal.json` and `grok-1.0.92-goal-pause.json` | native: sends `/goal <text>` or `/goal clear` as the prompt; the rpc driver reports `active` and `user_paused` as a `goal` line `set` (the objective) and `cleared` or `complete` as `cleared`. The typed prompt alone does not set it |
| Muse | as the drivers file runs it | yes: `goal/set`, `goal/clear`, `goal/pause`, `goal/resume`, `session/goalChanged` | the binary's method names | the text |
| Antigravity | `agy` as installed | a `/goal` command in its changelog; no ACP method for it found | the binary's strings | the text |

The window gives immediate feedback when you enter a goal. The server records native goal state when the harness confirms it. Clearing or completing the goal removes it. Codex
also reports objectives that are paused, blocked or limited. Their bar stays hidden until Codex reports them active again. A harness that does not take the command (Claude
refusing it, or ending the turn without running it) shows no goal, and nothing is written into the session: the server
log has "goal command refused by the harness: <cause>", and the AI is told at its next turn, in its return summary
(docs/coming-back.md), which no window draws. A text goal is shown only once its text reached the AI's driver: one
refused on the way (no driver for the AI, the AI not in ais.json) is not set, the refusal itself says why, and the
server log has "goal not set" (Glenn, 2026-12-04: "remove arll these, log only."). The goal shown is always one the AI has (Glenn, 2026-12-02: "Advertising
a goal feature and drawing it in big gold bar ... then it does nothding... is pretty lame").

When upgrading a Codex session with an older text reminder, nexus retires the reminder and says so in the server log
only ("goal old text reminder ended"). The person can issue `/goal <objective>` to set it in Codex. When a thread already has an active native goal,
the app-server supplies its objective on attachment. Codex chooses the settings for its autonomous turns. A new
model or effort selection applies on the next turn nexus starts. Codex 0.167.2 started a second goal turn after the
first completed in a local Responses fixture. A person's message can enter that turn once, or start an ordinary
turn when Codex is idle. nexus sends it immediately in either case. A queued Codex goal waits its turn in FIFO
order. Each command travels separately so adjacent text cannot change its objective.

The window shows the person's own `/goal <text>` on the press, ahead of the server (Glenn, 2026-12-02: "everything
driven by the user from input, must have immediate change (visuals, sounds...)"): the send blip, the sent bubble and
the goal's overlay with its text, as any send shows. The overlay holds from the press until the server shows that goal
(a text goal at once; a native one once its harness says it holds it); if the server refuses it (an answer in the
session after the press) or the AI is left not at work without it, the press's overlay goes and the server's goal, or
none, shows (`FrameHost::pressedGoals_`; `GoalClears` in `models/PressedLook.tla`, bound by `pressed_look_walk`; `window_functional_immediate_feedback` `goalShowsOnThePress`). `/goal` and
`/goal clear` are commands: no blip and no bubble, and a clear still waits for the server.

## The goal on the server

The server owns and persists the goal and, for a text goal, its next deadline (none for a native goal: `goalNextMs` 0). It continues while the client is hidden or disconnected,
including on a headless server. Reconnecting displays the authoritative goal again. A restart or missed interval sends
at most one reminder, never a catch-up burst. If the same goal is already waiting for the harness, no duplicate is added.
A new session starts without a goal; changing the account or harness of this session retains its goal.

An active goal shows as its own text and nothing else: bold, white, centred at the top of the output area, inside it
and the panel's footer padding below its top edge, inside an outline that hugs the text (a small even padding) in the
prompt caret's orange lamp: the same colour, glow, pulse, HDR headroom and reduced-motion and power behaviour, from one
source. It is drawn over the transcript, which scrolls under it; it takes no layout space, so nothing moves when it comes
or goes, and it takes no pointer. It is at most a third of the output area wide (a longer goal wraps inside that width)
and a third of it high (past that its last line ends with "…"; `/goal` still answers the whole text). It shows in hide
mode, in every tab whose session has a goal and only there, under popups and the help sheet. Its look is the client
policy's `transcript_style.goal_*` ([UI configuration](ui-configuration.md)). It stays until the server confirms
cancellation; losing the connection cannot falsely claim that a goal was stopped. A stopped or cleared goal writes no notice to the transcript (the goal bar going away is the signal; the policy owns it, and `goal_stopped_text` is empty by default).
The help command documents goal commands, cancellation, and the current command and keyboard bindings.

The goal text, deadline and resulting turn changes commit together before driver effects. Timed delivery bypasses
slash-command parsing: a goal containing `/clear` is text for the harness, never a nexus command. Existing message
size, admission and authentication checks still apply. A refused timed delivery reports its reason and waits another
interval before retrying. A store failure does not advance the deadline or dispatch the turn.

The server log tells each goal's life by session, AI and the goal's length in bytes, never its text: `goal set`, `goal
reminder handed to its driver`, `goal reminder passed over (the goal is already waiting)`, `goal reminder not sent
(refused)` and `goal stopped`; for a native goal, `goal command handed to the harness`, `goal set (the harness holds it)`,
`goal command refused by the harness` and `goal stopped` (`Hub::logGoal`; `server_unit_goals`). The model is
`models/SessionGoal.tla`, and the hub's walk of both paths is trace-checked against it (`tlc_session_goal_*`). A driver may still skip a reminder it was handed
(out of credits until a known reset: [the code that runs you](the-code-that-runs-you.md)).
