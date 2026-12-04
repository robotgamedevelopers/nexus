"""Drives the real rpc driver's handling of the AI's tool connection (nexus_rpc.tool_link.ToolLink, driver.Rpc.read)
with a seeded random walk, and writes its trace as a TLA+ module (ToolLinkTraceData.tla) for
models/ToolLinkTrace.tla, under which TLC checks that the trace is a behaviour of models/ToolLink.tla.

    python3 tool_link_walk.py <seed> <steps> <out.tla> [--faulty-deaf | --faulty-stale | --faulty-silent]

An odd seed walks Muse, which the driver tells to reconnect (Tell); an even seed walks Grok, which it cannot tell, so
its host is replaced at the next turn. The walk plays the harness in this process: whether its connection to the tools is up, its mcpServer/forfeited notices, and
its answers to the driver's mcpServer/reconnect requests (reconnected, already up, or refused), in the forms Muse
1.4.25's MSP schema gives (`muse schema generate-json-schema --experimental`). The driver's code reads Muse's lines
through the real Rpc.read, which routes a forfeit and a reconnect's answer to the real ToolLink and writes its
requests through Rpc.write; a drop on the driver's own side calls ToolLink.dropped, as project_tools.serve does. A
turn on a host whose link is down asks ToolLink.replace, as driver.Turn.run does, and then, as Turn.run does, ends the
host and starts a new one: a new link, a new Rpc, a new connection. A connection the harness ends with no notice (and
the one a forfeit ends) reaches the driver's side of the socket later: the walk then runs the real
project_tools.serve_connection to its end over that connection, which tells the real ToolLink; a connection Muse
restarts is opened through serve_connection's start the same way. Each record is one step of ToolLink.tla and the
state after it.

It is a pure function of its arguments: its random numbers come from the seed, no clock, nothing leaves the process.

--faulty-deaf walks the driver before ToolLink.tla (WToolLinkDeaf): no link on the Rpc, so a forfeit is passed to the
turn's reader and nothing is asked, and its own side's drop is silent. --faulty-stale walks a driver that takes any
answer as the latest's (WToolLinkStale). --faulty-silent walks the driver before 2026-12-03 (WToolLinkSilent), which
passed over the end of a connection the harness closed with no notice. TLC must reject each trace with TraceMatches
violated: the binding can fail.
"""

import asyncio
import json
import random
import sys
from pathlib import Path

from nexus_rpc import driver, project_tools, tool_link

SID = "walk-session"
LIMIT = tool_link.RETRIES
MAX_STEPS = 8
MAX_QUEUE = 3
FAULTS = ("deaf", "stale", "silent")
MARK = {"jsonrpc": "2.0", "method": "walk/mark", "params": {}}


class Stale(tool_link.ToolLink):
    """A driver that takes the answer to any of its reconnects as the latest's while it waits on one."""

    async def answered(self, msg):
        msg = {**msg, "id": f"{tool_link.RECONNECT}{self.asked}"}
        if self.state == "reconnecting":
            await super().answered(msg)


class Silent(tool_link.ToolLink):
    """The driver before 2026-12-03: the end of a connection the harness closed with no notice is passed over."""

    async def closed(self, cause):
        self.left()


class Connection:
    """One harness connection to the tools, as project_tools.serve_connection serves it: opened when the walk starts
    it, ended (the harness closed its end) when the walk lets the driver hear it."""

    def __init__(self, link):
        self.reader = asyncio.StreamReader()
        writer = type("W", (), {"write": lambda self, d: None, "drain": lambda self: asyncio.sleep(0),
                                "close": lambda self: None})()

        async def respond(msg, send):
            return {"jsonrpc": "2.0", "id": msg["id"], "result": {}}
        self.task = asyncio.ensure_future(project_tools.serve_connection(self.reader, writer, respond, link))

    async def opened(self):
        await asyncio.sleep(0)  # serve_connection's start: the link counts it

    async def heard(self):
        self.reader.feed_eof()
        await self.task


class Harness:
    """The harness's end of the driver's stream: lines fed to Rpc.read, and the requests Rpc.write wrote."""

    def __init__(self):
        self.reader = asyncio.StreamReader(limit=driver.RPC_LINE_LIMIT)
        self.written = []
        harness = self

        class Stdin:
            def write(self, data):
                harness.written.append(json.loads(data))

            async def drain(self):
                pass

        self.proc = type("Proc", (), {"stdout": self.reader, "stdin": Stdin()})()


class Walk:
    def __init__(self, seed, steps, faulty):
        self.rng = random.Random(seed)
        self.steps = steps
        self.faulty = faulty
        self.conn = "up"
        self.hq = []        # Muse's lines not yet read: (record, message)
        self.dq = []        # the driver's requests Muse has not taken: their numbers
        self.taken = 0      # harness steps taken (Forfeit, Close and Drop)
        self.tell = seed % 2 == 1
        self.records = []
        self.conns = []     # the harness's connections open on the driver's side, oldest first
        self.ended = []     # those the harness ended, which the driver has not heard yet (at most one: eof)

    async def start(self):
        """A host's start: a new link and Rpc, attached as driver.Turn.run attaches them for Muse, and the harness's
        connection to the tools opened."""
        self.harness = Harness()
        self.rpc = driver.Rpc(self.harness.proc)
        kind = {"stale": Stale, "silent": Silent}.get(self.faulty, tool_link.ToolLink)
        self.link = kind("muse" if self.tell else "grok", log=lambda line: None)
        if self.tell:
            if self.faulty != "deaf":
                self.rpc.link = self.link
            self.link.attach(self.rpc.write, SID)
        self.conns, self.ended = [], []
        await self.connect()

    async def connect(self):
        conn = Connection(self.link)
        await conn.opened()
        self.conns.append(conn)

    def end_one(self):
        """The harness ends its live connection (the newest): the driver hears it later."""
        self.ended.append(self.conns.pop())

    def collect(self):
        """The requests the driver wrote since the last step, onto Muse's queue."""
        for m in self.harness.written:
            assert m["method"] == "mcpServer/reconnect" and m["params"] == {"sessionId": SID, "server": "nexus"}
            self.dq.append(int(m["id"].removeprefix(tool_link.RECONNECT)))
        self.harness.written.clear()

    def record(self, op, outcome=""):
        self.records.append({
            "op": op, "outcome": outcome, "conn": self.conn, "link": self.link.state, "tries": self.link.tries, "asked": self.link.asked,
            "hq": [r for r, _ in self.hq], "dq": list(self.dq), "eof": bool(self.ended), "steps": self.taken})

    async def read(self):
        record, message = self.hq.pop(0)
        self.harness.reader.feed_data(json.dumps(message).encode() + b"\n" + json.dumps(MARK).encode() + b"\n")
        # The turn's reader gets what the driver does not take for itself; the mark ends the step.
        while (await self.rpc.read()).get("method") != "walk/mark":
            pass
        self.collect()

    def choices(self):
        out = []
        if self.taken < MAX_STEPS and self.conn == "up":
            if self.tell and not self.ended and len(self.hq) < MAX_QUEUE:
                out += [("forfeit", None)] * 2
            if not self.ended:
                out += [("close", None)]
            if self.link.state != "down" and len(self.dq) < MAX_QUEUE:
                out += [("drop", None)]
        if self.ended and (not self.tell or len(self.dq) < MAX_QUEUE):
            out += [("hear", None)] * 2
        if self.dq and len(self.hq) < MAX_QUEUE:
            outcomes = ["up"] if self.conn == "up" else ["restart", "restart", "refuse"]
            out += [("take", o) for o in outcomes] * 2
        if self.hq and len(self.dq) < MAX_QUEUE:
            out += [("read", None)] * 3
        if self.link.state == "down":
            out += [("turn", None)]
        return out

    async def step(self):
        options = self.choices()
        if not options:
            return False
        op, arg = self.rng.choice(options)
        if op == "close":
            self.taken += 1
            self.conn = "closed"
            self.end_one()
        elif op == "hear":
            await self.ended.pop().heard()
            self.collect()
        elif op == "forfeit":
            self.taken += 1
            self.conn = "closed"
            self.end_one()
            self.hq.append(({"kind": "forfeit", "ok": False, "n": 0}, {"jsonrpc": "2.0", "method": "mcpServer/forfeited",
                            "params": {"sessionId": SID, "server": "nexus", "reason": "operationTimeout",
                                       "consecutiveFailedReconnects": 0}}))
        elif op == "drop":
            self.taken += 1
            self.conn = "closed"
            # The driver's own side ends the live connection (serve_connection: left, then dropped).
            self.conns.pop()
            if self.faulty == "deaf":
                self.link.left()
            else:
                self.link.left()
                await self.link.dropped("ValueError: a line that is not JSON")
                self.collect()
        elif op == "take":
            n = self.dq.pop(0)
            ident = f"{tool_link.RECONNECT}{n}"
            if arg == "refuse":
                answer = {"jsonrpc": "2.0", "id": ident, "error": {"code": -32000, "message": "server failed to start"}}
            else:
                answer = {"jsonrpc": "2.0", "id": ident, "result": {"reconnected": arg == "restart"}}
                if arg == "restart":
                    await self.connect()    # Muse starts its server again: a new connection
                self.conn = "up"
            self.hq.append(({"kind": "answer", "ok": arg != "refuse", "n": n}, answer))
        elif op == "read":
            await self.read()
        else:
            assert self.link.replace()
            self.link.end()     # the host ends: its connections with it (driver.Turn.release)
            for conn in self.conns + self.ended:
                await conn.heard()
            self.conn, self.hq, self.dq = "up", [], []
            await self.start()
        self.record(op, arg if op == "take" else "")
        return True

    async def main(self):
        await self.start()
        while len(self.records) < self.steps and await self.step():
            pass


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, list):
        return "<<" + ", ".join(tla(v) for v in value) + ">>"
    if isinstance(value, dict):
        return "[" + ", ".join(f"{k} |-> {tla(v)}" for k, v in value.items()) + "]"
    raise TypeError(value)


def write(walk, out):
    rows = [tla(r) for r in walk.records]
    Path(out).write_text(
        "------------------------ MODULE ToolLinkTraceData ------------------------\n"
        "\\* Written by drivers/rpc/tool_link_walk.py: a trace of the real rpc driver's handling of the AI's tool\n"
        "\\* connection, for ToolLinkTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceLimit == {LIMIT}\nTraceMaxSteps == {MAX_STEPS}\nTraceMaxQueue == {MAX_QUEUE}\n"
        f"TraceTell == {tla(walk.tell)}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"tool_link_walk.py: unknown argument {arg}")
    async def run():
        walk = Walk(seed, steps, faulty)
        await walk.main()
        return walk
    walk = asyncio.run(run())
    write(walk, out)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    print(json.dumps({"records": len(walk.records), "steps": kinds}, sort_keys=True))


if __name__ == "__main__":
    main()
