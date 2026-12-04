"""The AI's connection to its nexus tools, kept up for the life of the harness's host (models/ToolLink.tla).

A harness reaches the tools project_tools serves through one stdio MCP server: `/usr/bin/nc -U <socket>`, which the
harness starts and which joins it to the driver's socket. On 2026-12-01 a Muse AI's every nexus tool (bus, ssh,
GitHub, the shell) answered "MCP stdio connection is closed" for hours, across many turns, until the server was
restarted. The server's log shows its last call to reach the driver: a nexus_ssh run that ended at broker_tools.run's
600 s bound (TimeoutError), far past Muse's per-call deadline of 3 minutes; no call of that AI reached the driver
after it, through three server swaps that adopted the same driver, until the restart started a new one. Muse 1.4.25
forfeits a stdio MCP server whose request passes its deadline: it ends the connection and says so with an
`mcpServer/forfeited` notice (reason `operationTimeout`), then "reconnects only when told", by its holder's
`mcpServer/reconnect` (its MSP schema, `muse schema generate-json-schema --experimental`). The driver did not read the
notice, so nothing told Muse to reconnect, and the host, kept between turns while sub-agents ran on it
(driver.Turn.idle), carried the closed connection into every later turn.

Every harness's connection can also end with no notice: the harness's MCP client or its `nc` goes away while the
harness runs on (Codex, Grok and Antigravity say nothing when it does, and have no request that restarts one MCP server
inside a running process; Muse may forfeit without a notice reaching the driver). Before 2026-12-03 the driver passed
such an end over in silence (project_tools.serve: `except ConnectionError: pass`), and a host kept or parked between
turns (Antigravity parks after every turn) carried the dead connection into every later turn.

What this module does:
- every connection the harness opens is counted (opened, closed): when the last one ends while the host runs on and
  the driver is not ending it (end), the AI's tools are gone; that is logged with its cause, and the link brings them
  back the one way its harness has: Muse is told to reconnect at once; any other harness's host is ended at the next
  turn's start and a new one started, with a new connection (replace);
- a forfeit is read (Rpc.read), logged with its cause, and answered with `mcpServer/reconnect` at once;
- a connection the driver's own side ends with an error (project_tools.serve) is logged with its cause, and the
  harness is told to reconnect the same way (Muse answers `reconnected: false` when the server is already up);
- a reconnect Muse refuses is asked again, up to RETRIES times; then the link is down, and the next turn on the host
  ends that host and starts a new one, with a new connection (driver.Turn.run), so no turn is left on dead tools;
- the AI is told: the first tool result after the link came back carries one line saying what dropped and why, and
  how it came back (note); the words are defined once, in tests/driver/tool_link_cases.json, and said the same by the
  Claude driver (drivers/claude/src/tool-link.ts).

Nothing here reads a clock or does I/O but through the `write` it is given (Rpc.write) and `log` (the server's log).
"""

import sys

# The server name the driver gives its tools in a Muse session (backends.muse: config.mcpServers.nexus).
MUSE_SERVER = "nexus"
# Refused reconnects asked again before the link is down and the host is replaced at the next turn (Limit in
# models/ToolLink.tla). Muse's own consecutiveFailedReconnects counts the same thing on its side.
RETRIES = 2
# The JSON-RPC id prefix of the mcpServer/reconnect requests the driver sends; their answers are not a call's.
RECONNECT = "nexus-reconnect-"
# Muse's forfeit reasons (McpForfeitReason, an open enum), in words for the log and the AI.
REASONS = {
    "operationTimeout": "a tool call passed the harness's deadline for one call",
    "framingDesync": "the harness lost the message boundaries on the connection",
    "notificationTimeout": "a notification to the tools could not be written in time",
    "cancelNotificationFailed": "a cancel could not be written to the tools",
}


def note(outcome, cause):
    """The one line the AI is given with its first tool result after its tools came back (tests/driver/
    tool_link_cases.json): "reconnected", inside the same harness process; "new-host", in a new process, this turn."""
    if outcome == "reconnected":
        return (f"nexus: your connection to the nexus tools dropped ({cause}) and nexus reconnected it; a call that "
                "was running when it dropped got no answer, so run it again if you still need it.")
    if outcome == "new-host":
        return (f"nexus: your connection to the nexus tools dropped ({cause}) and your harness could not reconnect it "
                "inside its process, so nexus started this turn in a new one with the tools back; a call that was "
                "running when it dropped got no answer, and what ran in the old process (its sub-agents among "
                "them) ended, so run again what you still need.")
    raise ValueError(outcome)


def stderr(line):
    print(line, file=sys.stderr, flush=True)


class ToolLink:
    """The driver's view of the harness's connection to the nexus tools: "up", "reconnecting" (a reconnect asked and
    not yet answered well) or "down" (given up: the host is replaced at the next turn)."""

    def __init__(self, harness, log=stderr):
        self.harness = harness
        self.log = log
        self.state = "up"
        self.write = None       # Rpc.write once the host runs, for a harness that reconnects when told (Muse)
        self.session = None     # the root session, for a reconnect after a drop on the driver's own side
        self.asked = 0          # reconnect requests written, for their ids
        self.tries = 0          # refused reconnects since the link was last up
        self.cause = None       # why it last dropped, in words
        self.drops = []         # (cause, outcome) of each drop on this host, oldest first, for nexus_health
        self.unsaid = None      # the line the AI has not been given yet
        self.pending = None     # (session, server) of the reconnect asked last
        self.open = 0           # the harness's connections to the tools open now (project_tools.serve)
        self.ending = False     # the driver ends the host: a connection that ends now is no drop (end)

    def attach(self, write, session=None):
        self.write = write
        if session is not None:
            self.session = session

    async def ask(self, session, server):
        self.state = "reconnecting"
        self.asked += 1
        self.pending = (session, server)
        try:
            await self.write({"id": f"{RECONNECT}{self.asked}", "method": "mcpServer/reconnect",
                              "params": {"sessionId": session, "server": server}})
        except (OSError, RuntimeError) as error:   # the harness's stdin is gone: so is the harness
            self.give_up(f"the harness could not be asked to reconnect ({type(error).__name__})")

    def give_up(self, why):
        self.state = "down"
        self.drops.append((self.cause, "down"))
        self.log(f"nexus-rpc-driver: {self.harness}: the AI's nexus tools are down ({self.cause}); {why}. The next "
                 "turn ends this host and starts a new one with a new connection.")

    async def forfeited(self, params):
        """Muse's mcpServer/forfeited: it ended the connection to one MCP server. Log it and tell it to reconnect."""
        session, server = params.get("sessionId"), params.get("server")
        reason = params.get("reason")
        self.cause = (f"the harness ended the connection: {REASONS.get(reason, 'its reason')} "
                      f"({reason or 'none given'})")
        self.log(f"nexus-rpc-driver: {self.harness}: tool server {server!r} of session {session} forfeited: "
                 f"{self.cause}; {params.get('consecutiveFailedReconnects', 0)} failed reconnects before; reconnecting")
        if not isinstance(session, str) or not isinstance(server, str) or self.write is None:
            self.give_up("the notice named no session or server to reconnect")
            return
        await self.ask(session, server)

    def opened(self):
        """The harness opened a connection to the tools (project_tools.serve)."""
        self.open += 1

    def left(self):
        """A connection ended on the driver's own side (dropped follows)."""
        self.open = max(0, self.open - 1)

    def end(self):
        """The driver ends the host (driver.Turn.run, release): its connections end with it, and that is no drop."""
        self.ending = True

    async def closed(self, cause):
        """The harness's end of a connection went away with no notice (project_tools.serve). While the host runs on
        and no other connection is open, the AI's tools are gone: logged, and brought back the way its harness has."""
        self.left()
        if self.ending or self.open > 0 or self.state == "down":
            return
        # A reconnect in flight is asked again: its answer may speak of the connection that just ended (ToolLink.tla
        # Hear). Its cause, a forfeit's, is kept.
        if self.state == "up":
            self.cause = f"the connection ended: {cause}"
        if self.write is None or self.session is None:
            self.give_up(f"{self.harness} has no request that reconnects it inside its process")
            return
        self.log(f"nexus-rpc-driver: {self.harness}: {self.cause}; reconnecting")
        await self.ask(self.session, MUSE_SERVER)

    async def dropped(self, cause):
        """The driver's own side of the connection ended with an error (project_tools.serve)."""
        self.cause = f"the nexus side of the connection failed: {cause}"
        if self.state == "down":
            return
        if self.write is None or self.session is None:
            self.log(f"nexus-rpc-driver: {self.harness}: {self.cause}")
            self.give_up(f"{self.harness} cannot be told to reconnect")
            return
        self.log(f"nexus-rpc-driver: {self.harness}: {self.cause}; reconnecting")
        await self.ask(self.session, MUSE_SERVER)

    async def answered(self, msg):
        """The answer to one of our mcpServer/reconnect requests (Rpc.read). Only the answer to the latest one counts:
        an older one was overtaken by a drop or forfeit since, and says nothing of the connection now."""
        if msg.get("id") != f"{RECONNECT}{self.asked}":
            return
        if "error" not in msg:
            restarted = isinstance(msg.get("result"), dict) and msg["result"].get("reconnected") is True
            if self.state == "reconnecting":
                self.state, self.tries = "up", 0
                self.drops.append((self.cause, "reconnected"))
                self.unsaid = note("reconnected", self.cause)
                self.log(f"nexus-rpc-driver: {self.harness}: the AI's nexus tools are up again "
                         f"({'restarted' if restarted else 'already up'})")
            return
        error = msg.get("error")
        words = " ".join(str(error.get("message", "") if isinstance(error, dict) else error).split())[:300]
        if self.state != "reconnecting":
            return
        if self.tries < RETRIES:
            self.tries += 1
            self.log(f"nexus-rpc-driver: {self.harness}: the harness refused the reconnect ({words}); asking again")
            await self.ask(*self.pending)
        else:
            self.give_up(f"the harness refused {RETRIES + 1} reconnects, the last with: {words}")

    def replace(self):
        """At a turn's start on a kept host: whether its tools are down, so the host must be ended and a new one
        started (driver.Turn.run). Logged with the cause."""
        if self.state != "down":
            return False
        self.log(f"nexus-rpc-driver: {self.harness}: starting a new host for this turn: the last one's nexus tools "
                 f"were down ({self.cause})")
        return True

    def carry(self, old):
        """A new host's link, after `old` was replaced (driver.Turn.run): the AI is told with its first tool result
        what dropped and that its tools are back in a new process."""
        if old is not None and old.state == "down":
            self.unsaid = note("new-host", old.cause)
        return self


def with_note(result, link):
    """A tool's result with the link's unsaid line added as one more text part: the AI is told once, with its next
    tool result after the link came back."""
    if link and link.unsaid and isinstance(result, dict) and isinstance(result.get("content"), list):
        note, link.unsaid = link.unsaid, None
        return {**result, "content": [*result["content"], {"type": "text", "text": note}]}
    return result
