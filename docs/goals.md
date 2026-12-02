# Repeating session goals

`/goal <text>` sends the literal text immediately and repeats it every five minutes in this session, through whichever
harness the session uses. Setting another goal replaces the old one and restarts the interval. `/goal` shows its status;
`/goal clear` or `/goal off` stops future repetitions. Command–Delete also stops the goal while clearing the composer and held message.
A turn already submitted is not recalled; Command–Escape stops current work.

The server owns and persists the goal and its next deadline. It continues while the client is hidden or disconnected,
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
cancellation; losing the connection cannot falsely claim that a goal was stopped.
The help command documents goal commands, cancellation, and the current command and keyboard bindings.

The goal text, deadline and resulting turn changes commit together before driver effects. Timed delivery bypasses
slash-command parsing: a goal containing `/clear` is text for the harness, never a Nexus command. Existing message
size, admission and authentication checks still apply. A refused timed delivery reports its reason and waits another
interval before retrying. A store failure does not advance the deadline or dispatch the turn.

The server log tells each goal's life by session, AI and the goal's length in bytes, never its text: `goal set`, `goal
reminder handed to its driver`, `goal reminder passed over (the goal is already waiting)`, `goal reminder not sent
(refused)` and `goal stopped` (`Hub::logGoal`; `server_unit_goals`). A driver may still skip a reminder it was handed
(out of credits until a known reset: [the code that runs you](the-code-that-runs-you.md)).
