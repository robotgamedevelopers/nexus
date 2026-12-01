"""Drives the real rpc driver's handling of the AI's tool connection (nexus_rpc.tool_link.ToolLink, driver.Rpc.read)
with a seeded random walk, and writes its trace as a TLA+ module (ToolLinkTraceData.tla) for
models/ToolLinkTrace.tla, under which TLC checks that the trace is a behaviour of models/ToolLink.tla.

    python3 tool_link_walk.py <seed> <steps> <out.tla> [--faulty-deaf | --faulty-stale]

The walk plays Muse in this process: whether its connection to the tools is up, its mcpServer/forfeited notices, and
its answers to the driver's mcpServer/reconnect requests (reconnected, already up, or refused), in the forms Muse
1.4.25's MSP schema gives (`muse schema generate-json-schema --experimental`). The driver's code reads Muse's lines
through the real Rpc.read, which routes a forfeit and a reconnect's answer to the real ToolLink and writes its
requests through Rpc.write; a drop on the driver's own side calls ToolLink.dropped, as project_tools.serve does. A
turn on a host whose link is down asks ToolLink.replace, as driver.Turn.run does, and then, as Turn.run does, ends the
host and starts a new one: a new link, a new Rpc, a new connection. Each record is one step of ToolLink.tla and the
state after it.

It is a pure function of its arguments: its random numbers come from the seed, no clock, nothing leaves the process.

--faulty-deaf walks the driver before ToolLink.tla (WToolLinkDeaf): no link on the Rpc, so a forfeit is passed to the
turn's reader and nothing is asked, and its own side's drop is silent. --faulty-stale walks a driver that takes any
answer as the latest's (WToolLinkStale). TLC must reject each trace with TraceMatches violated: the binding can fail.
"""

import asyncio
import json
import random
import sys
from pathlib import Path

from nexus_rpc import driver, tool_link

SID = "walk-session"
LIMIT = tool_link.RETRIES
MAX_STEPS = 8
MAX_QUEUE = 3
FAULTS = ("deaf", "stale")
MARK = {"jsonrpc": "2.0", "method": "walk/mark", "params": {}}


class Stale(tool_link.ToolLink):
    """A driver that takes the answer to any of its reconnects as the latest's while it waits on one."""

    async def answered(self, msg):
        msg = {**msg, "id": f"{tool_link.RECONNECT}{self.asked}"}
        if self.state == "reconnecting":
            await super().answered(msg)


class Harness:
    """Muse's end of the driver's stream: lines fed to Rpc.read, and the requests Rpc.write wrote."""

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
        self.taken = 0      # harness steps taken (Forfeit and Drop)
        self.records = []
        self.start()

    def start(self):
        """A host's start: a new link and Rpc, attached as driver.Turn.run attaches them for Muse."""
        self.harness = Harness()
        self.rpc = driver.Rpc(self.harness.proc)
        self.link = (Stale if self.faulty == "stale" else tool_link.ToolLink)("muse", log=lambda line: None)
        if self.faulty != "deaf":
            self.rpc.link = self.link
        self.link.attach(self.rpc.write, SID)

    def collect(self):
        """The requests the driver wrote since the last step, onto Muse's queue."""
        for m in self.harness.written:
            assert m["method"] == "mcpServer/reconnect" and m["params"] == {"sessionId": SID, "server": "nexus"}
            self.dq.append(int(m["id"].removeprefix(tool_link.RECONNECT)))
        self.harness.written.clear()

    def record(self, op, outcome=""):
        self.records.append({
            "op": op, "outcome": outcome, "conn": self.conn, "link": self.link.state, "tries": self.link.tries, "asked": self.link.asked,
            "hq": [r for r, _ in self.hq], "dq": list(self.dq), "steps": self.taken})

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
            if len(self.hq) < MAX_QUEUE:
                out += [("forfeit", None)] * 2
            if self.link.state != "down" and len(self.dq) < MAX_QUEUE:
                out += [("drop", None)]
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
        if op == "forfeit":
            self.taken += 1
            self.conn = "closed"
            self.hq.append(({"kind": "forfeit", "ok": False, "n": 0}, {"jsonrpc": "2.0", "method": "mcpServer/forfeited",
                            "params": {"sessionId": SID, "server": "nexus", "reason": "operationTimeout",
                                       "consecutiveFailedReconnects": 0}}))
        elif op == "drop":
            self.taken += 1
            self.conn = "closed"
            if self.faulty != "deaf":
                await self.link.dropped("ValueError: a line that is not JSON")
                self.collect()
        elif op == "take":
            n = self.dq.pop(0)
            ident = f"{tool_link.RECONNECT}{n}"
            if arg == "refuse":
                answer = {"jsonrpc": "2.0", "id": ident, "error": {"code": -32000, "message": "server failed to start"}}
            else:
                answer = {"jsonrpc": "2.0", "id": ident, "result": {"reconnected": arg == "restart"}}
                self.conn = "up"
            self.hq.append(({"kind": "answer", "ok": arg != "refuse", "n": n}, answer))
        elif op == "read":
            await self.read()
        else:
            assert self.link.replace()
            self.conn, self.hq, self.dq = "up", [], []
            self.start()
        self.record(op, arg if op == "take" else "")
        return True

    async def main(self):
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
