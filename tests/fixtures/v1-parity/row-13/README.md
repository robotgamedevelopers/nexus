# v1 parity fixture: PORTS row 13

Row 13 of PORTS.md: v1.0.21, PR #935 (merge 2460a3f91, change 4430e1f89, "drivers: the restart notice only after a
real restart, on every harness"). Behaviour: the restart notice is given only after a real restart, on every harness.
v2 home: `app/drivers/sessions.cpp` (the RETURNED/restart text `turn_prompt` puts before a prompt). Done check: two
turns without a restart carry no notice; a turn after a forced restart carries exactly one.

All data is synthetic (invented prompts, session ids and AI names). The answers are release v1.0.80's (`6f6b54693`). Every
source line below is on main `01058c7a` (`git show 01058c7a:<path>`), where the cited code is the same.

## cases.json

- `strings`: v1's exact wording.
  - `ended`: the seven reasons a host ended, `drivers/rpc/nexus_rpc/driver.py:134-140` (`ENDED_*`), and where each
    is set: idle reap 626, exits by itself 635, own work between turns 639, sign-out 1409, tools 1416, end of a turn
    1750-1752 (stopped / failed / idle / exited).
  - `reload_note_template`, `reload_note_harnesses`: `drivers/rpc/nexus_rpc/backends.py:2191-2205` (`reload_note`),
    `driver.py:128` (`RELOAD_NOTICE = {"antigravity"}`). The note goes first, then a blank line, then the prompt
    (`backends.py:2180-2182`).
  - `stopped_note_*`: `drivers/claude/src/driver.ts:2711-2718` (`stoppedNote`), given with the next prompt and joined
    by a blank line (`driver.ts:1754-1757`), set only when children ran (`driver.ts:1771-1778`).
  - `muse_close_reason_template`: `backends.py:976-985` (`muse_close_reason`).
  - `false_restart_phrases`: what no prompt may say within the server's life (docs/driver-protocol.md:594-596, "the AI
    hears that its work was stopped only when it was, and never that a server restarted when none did";
    models/RpcChildAgents.tla `NoFalseNotice`). The Antigravity note quotes agy's claim in order to deny it; the test
    removes that quotation before looking.
- `pure` (19 cases): inputs to v1's three functions and their exact outputs, for a v2 port's unit tests.
  - `reload_note`: each `ENDED_*` reason on a loaded Antigravity conversation gives the note; none on the first host of
    a driver's life (a real restart), none on a new conversation, none on Codex, Grok or Muse
    (`drivers/rpc/test_driver.py:1314-1360`).
  - `stopped_note`: counts and plurals (`1 background command and 1 sub-agent`, `2 background commands`,
    `3 sub-agents`); nothing when nothing ran (`drivers/claude/test/unit/busy.test.ts:192-196, 203-226`).
  - `muse_close_reason`: names a restart only on the first host; otherwise "nexus ended it because <reason>"
    (`test_driver.py:1362-1380`).
- `scenarios` (6, run per harness: 11 runs): sequences of turns through v2's `DriverSessionManager`, with the text each
  harness must be given.
  - S1: two turns, no restart, Antigravity/Grok/Codex/Claude: each prompt exactly as written, one process.
  - S2: nexus-server dies with turn 1 open (Antigravity, Codex): turn 2 carries exactly one notice, naming the
    restart, and never v1's "there was no restart" note (the first host after a real restart:
    `test_driver.py:1340-1346`); turn 3 carries none.
  - S3: Antigravity's process ends by itself between turns: the next turn loads the conversation (`session/new` then
    `session/load`) and its prompt is v1's note with `ENDED_EXITED`, a blank line, then the prompt; the turn after, on
    the same host, carries nothing (`test_driver.py:1314-1338`).
  - S4: the same on Grok and Codex: nothing is added (`test_driver.py:1348-1360`).
  - S5: Claude's process ends while a background sub-agent ran: the next prompt carries exactly one note, v1's stopped
    note for 1 sub-agent ("There was no server restart"), and no RETURNED text; the turn after carries none
    (`busy.test.ts:164-201`). The `why` is left open: v1's Claude driver named its own cause (a renewed login, tools
    down), and v2's cause words are the port's to choose.
  - S6: the same with nothing running: nothing is said (`busy.test.ts:203-226`).

## Not covered as scenarios

- Muse's close reason: v2 closes a Muse session's leftover sub-agents by rewriting its journal
  (`app/drivers/wall_spec.cpp` `settle_muse_session_subagents`), with no reason text the AI reads; the strings are kept
  in `pure.muse_close_reason` for when it has one.
- A stopped or failed turn, a sign-out, tools that cannot be reconnected: in v1 each ends the rpc host. v2 keeps one
  vendor process per session and does not end it at those, so there is no new host and no note is owed; the reasons
  are kept in `strings.ended` for a port that does end it.
