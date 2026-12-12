"""Drives the real rpc driver's turn, steering and stop (nexus_rpc.driver: serve, Turn.run, Turn.steering, push_steers,
steer_answer, steered_end, reap, end_tree; nexus_rpc.backends: codex, codex_prompt, codex_idle) with a seeded random
walk, and writes its trace as a TLA+ module (TurnStopTraceData.tla) for models/TurnStopTrace.tla, under which TLC
checks that the trace is a behaviour of models/TurnStop.tla.

    python3 turn_walk.py <seed> <steps> <out.tla> [--antigravity] [--faulty-ends-unanswered |
                                                   --faulty-interrupt-kills | --faulty-tool-survives |
                                                   --faulty-held-behind-agents]

The walk plays Codex's app server in this process (wake_walk.App, as recorded in fixtures/codex-0.167.2-*.json): the
harness's turn, a tool command it runs in a process group of its own (a row of the process table the driver reads,
harness_tree), a sub-agent it spawns and that finishes, its answer to each message the driver writes into the turn
(turn/steer: taken in, or refused), and its turn completing. It plays the server too, by nexus-server's rules for a
turn (a send when none runs, the oldest queued prompt first), a steer (written into the running turn) and a stop
(written to the driver once, while the turn runs), reading the driver's lines as they come; and the person, who
queues prompts and presses stop. Each record is one step of TurnStop.tla and the state after it: the server's turn,
the stop on its way, the driver's turn as the code stands (idle, working, ending in Turn.steered_end, cancelling, or
reaping once the harness is ended), the harness, its tool, the queue, its sub-agents, and the messages waiting in
the driver, written into the harness's turn unanswered, and refused. A step of the driver's own that follows another
(a stopped turn's harness ended, its done) is a record of its own; the record of the step that led to it is the
state just before it.

It is a pure function of its arguments: its random numbers come from the seed, its clock is the event loop's, which
nothing moves, and nothing leaves the process: no harness, no socket, no network, and no signal (the driver's kills go
to the walk's process table).

--faulty-ends-unanswered walks a driver whose turn ends without waiting for the harness's answers to what it wrote
into the turn (TurnStop.tla "endsunanswered"); --faulty-interrupt-kills one that delivers a refused message by
interrupting the turn, which ends the harness and its sub-agents ("interruptkills"); --faulty-tool-survives one that
ends the harness's group only, so a tool command in a group of its own outlives the stopped turn ("toolsurvives").
TLC must reject each one's trace: the binding can fail.

--antigravity, a seed above 100, or the fault held-behind-agents walks Antigravity's backend instead (TurnStop.tla
Queues; driver.QUEUES), over its ACP server as child_agents_walk.Harness plays it, which holds each session/prompt
open as agy holds one while its sub-agents run (fixtures/antigravity-1.5.16-subagent-prompt-during.json): the turn's
own prompt and each message written into the turn as a prompt of its own, answered in order, the oldest unanswered
the one the harness runs. Its sub-agents are that open prompt (agy reports no end of one), so the walk spawns none.
--faulty-held-behind-agents walks the driver before 2026-12-02, which, once the turn's own prompt was answered, held
every message the server wrote until the prompts written into the turn were answered, that is until agy's sub-agents
ended ("heldbehindagents").
"""

import argparse
import asyncio
import contextlib
import json
import logging
import os
import random
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

from child_agents_walk import SID, Harness, Provider as AcpProvider
from nexus_rpc import backends, codex_account, driver
from wake_walk import App, Clock, Provider

AGENTS = [f"a{i}" for i in range(1, 201)]
MAX_QUEUE = 200     # TurnStop.tla MaxQueue: the queue's bound and the messages written into turns, in all
TOOL_PID = 990001   # the tool command's process, in a group of its own: a row of the walk's process table only
FAULTS = ("ends-unanswered", "interrupt-kills", "tool-survives", "held-behind-agents", "steer-during-tool")


class SteeredApp(App):
    """Codex's app server, holding each turn/steer the driver writes until the walk answers it."""

    def __init__(self):
        super().__init__()
        self.steers = []    # the steer ids written to this app server, unanswered

    def request(self, msg):
        if msg.get("method") == "turn/steer" and isinstance(msg.get("id"), str):
            self.steers.append(int(msg["id"].removeprefix(driver.STEER)))
            return
        super().request(msg)

    def answer(self, ident, ok):
        self.steers.remove(ident)
        if ok:
            self.send({"id": f"{driver.STEER}{ident}", "result": {}})
        else:
            self.send({"id": f"{driver.STEER}{ident}", "error": {"code": -32600, "message": "no active turn to steer"}})


class QueuedApp(Harness):
    """Antigravity's ACP server: each session/prompt held open until the walk answers it, the turn's own (`ahead`) and
    each the driver writes into the turn, which agy runs in the order written."""

    def __init__(self, rng):
        super().__init__("antigravity", rng)
        self.steers = []    # the steer prompts written to this server, unanswered, oldest first
        self.ahead = False  # the turn's own prompt is unanswered
        self.tool_id = None

    def start_tool(self):
        self.seq += 1
        self.tool_id = f"walk-tool-{self.seq}"
        self.event("session/update", sessionId=SID, update={
            "sessionUpdate": "tool_call", "toolCallId": self.tool_id,
            "name": "call_mcp_tool", "status": "in_progress"})

    def end_tool(self):
        if self.tool_id is not None:
            tid, self.tool_id = self.tool_id, None
            self.event("session/update", sessionId=SID, update={
                "sessionUpdate": "tool_call_update", "toolCallId": tid, "status": "completed"})

    def request(self, msg):
        if msg.get("method") == "session/prompt" and isinstance(msg.get("id"), str):
            self.steers.append(int(msg["id"].removeprefix(driver.STEER)))
            return
        if msg.get("method") == "session/prompt":
            self.ahead = True
        super().request(msg)

    def running(self):
        """The steer the harness runs: the oldest unanswered, once the turn's own prompt is answered."""
        return None if self.ahead or not self.steers else self.steers[0]

    def complete(self):
        self.ahead = False
        self.finish_turn(True)

    def reply(self, ident, ok):
        self.steers.remove(ident)
        if ok:
            self.send({"id": f"{driver.STEER}{ident}", "result": {"stopReason": "end_turn"}})
        else:
            self.send({"id": f"{driver.STEER}{ident}", "error": {"code": -32603, "message": "prompt refused"}})


class Signals:
    """The driver's os, but for its signals: a kill reaches the walk's process table, never a real process."""

    def __init__(self, walk):
        self.walk = walk

    def __getattr__(self, name):
        return getattr(os, name)

    def killpg(self, pgid, sig):
        if pgid == TOOL_PID and self.walk.tool:
            self.walk.tool = False
            return
        raise ProcessLookupError(pgid)

    def kill(self, pid, sig):
        if pid == TOOL_PID and self.walk.tool:
            self.walk.tool = False
            return
        raise ProcessLookupError(pid)


class Walk:
    def __init__(self, seed, steps, faulty, room, harness="codex"):
        self.harness_name = harness
        self.queues = harness in driver.QUEUES
        self.rng = random.Random(seed)
        self.steps = steps
        self.faulty = faulty
        self.room = room
        self.records = []
        self.pending = None         # the step under way, not yet recorded
        self.over = False
        # The driver, as the walk sees it.
        self.reader = None
        self.serving = None
        self.turn = None            # its Turn
        self.task = None            # the task running Turn.run
        self.running = False        # Turn.run runs and has not written its done
        self.ending = False         # in Turn.steered_end: the harness's turn completed
        self.dead = False           # the harness ended (reap returned)
        self.remaining = 0          # the steers the turn settled with, given back
        self.app = None
        self.tool = False           # the harness's tool command runs
        self.activity = 0
        # The server and the person.
        self.s_turn = "idle"
        self.asked = False
        self.queue = 0
        self.woke = False
        self.last = 0
        self.ident = 0
        self.written = 0

    # ---- What the code is, seen from outside ----

    def d(self):
        if not self.running:
            return "idle"
        if self.dead:
            return "reaping"
        if self.task is not None and self.task.cancelling():
            return "cancelling"
        return "ending" if self.ending else "working"

    def harness(self):
        if not self.running:
            return "none"
        return "dead" if self.dead else "up"

    def msgs(self):
        """The messages waiting in the driver, written and not taken in, refused, and (QUEUES) taken in and running,
        their answer not yet come: written, out of the queue, unanswered."""
        t = self.turn
        if not self.running or t is None:   # after its done the queue is the server's
            return 0, 0, 0, 0
        queued = {i for i, _ in t.steers}
        running = len([i for i in t.flight if i not in queued])
        flight, refused = len(t.flight) - running, len(t.refused)
        return len(t.steers) - flight - refused, flight, refused, running

    def record(self, op, a=""):
        inbox, flight, refused, running = self.msgs()
        self.records.append({
            "op": op, "a": a, "turn": self.s_turn, "asked": self.asked, "driver": self.d(),
            "harness": self.harness(), "tool": "running" if self.tool else "none", "queue": self.queue,
            "agents": "running" if self.turn is not None and self.turn.children > 0 else "none",
            "inbox": inbox, "flight": flight, "refused": refused, "running": running})

    def flush(self):
        """Records the step under way as the state stands: called before a step of the driver's own that it led to."""
        if self.pending is not None:
            self.record(*self.pending)
            self.pending = None

    # ---- The driver's process ----

    def emit(self, kind, **fields):
        self.activity += 1
        if self.over:
            return
        if kind == "settled":
            # The queue is final from here: the step that led to it is recorded first (a host kept for its sub-agents
            # is not reaped, so nothing else of the driver's comes between).
            self.flush()
            self.remaining = len(self.turn.steers)
        elif kind == "done":
            self.flush()
            if fields["outcome"] not in ("ok", "stopped"):
                raise RuntimeError(f"turn_walk.py: the turn ended {fields['outcome']}")
            self.running = False
            self.s_turn = "idle"
            # The person's stop drops what the stopped turn did not take in, as it drops the queue (Glenn, 2026-12-10:
            # "stop clears queued prompts"; Supervisor::giveBack of the blank slate's turn; TurnStop.tla Drop).
            if fields["outcome"] != "stopped":
                self.queue += self.remaining
            self.remaining = 0
            self.record("reap" if fields["outcome"] == "stopped" else "finish")
        elif kind == "wake":
            self.woke = True

    async def settle(self):
        """Runs the loop until the driver and the app server are quiet: nothing ready for 64 rounds."""
        quiet, seen = 0, None
        while quiet < 64:
            await asyncio.sleep(0)
            now = self.activity
            quiet = quiet + 1 if now == seen else 0
            seen = now

    def start_driver(self):
        args = argparse.Namespace(
            harness=self.harness_name, binary=f"/walk/{self.harness_name}", account="walk", cwd=str(self.room),
            project_root=None, limit=None, write_dir=[], keep_out=[], no_sandbox=True, bus_sender=None, git_alias=None,
            resume=None, model=None, effort=None, provider=AcpProvider if self.queues else Provider, work_routes=None,
            instructions="Walk.", account_home=self.room)
        self.reader = asyncio.StreamReader(limit=driver.LIMIT + 1)
        self.serving = asyncio.ensure_future(driver.serve(args, self.reader))

    def feed(self, msg):
        self.reader.feed_data((json.dumps(msg) + "\n").encode())

    def install(self):
        walk = self
        real_init, real_run, real_end = driver.Turn.__init__, driver.Turn.run, driver.Turn.steered_end
        real_reaped, real_answer, real_reap = driver.Turn.reaped, driver.Turn.steer_answer, driver.reap
        real_end_tree = driver.end_tree

        def init(turn, *a, **k):
            real_init(turn, *a, **k)
            if walk.faulty == "steer-during-tool":
                turn._ignore_parent_tools = True
            walk.turn = turn

        async def run(turn):
            walk.task = asyncio.current_task()
            walk.running, walk.ending, walk.dead = True, False, False
            return await real_run(turn)

        async def steered_end(turn, rpc, handle=None):
            walk.ending = True
            if walk.faulty == "ends-unanswered":
                turn.target = None
                return
            await real_end(turn, rpc, handle)

        async def reap(proc, rpc, **k):
            walk.flush()
            await real_reap(proc, rpc, **k)
            walk.dead = True

        def reaped(turn):
            real_reaped(turn)
            if walk.running and walk.task is not None and walk.task.cancelling() and not walk.over:
                walk.record("cancel")

        def steer_answer(turn, ident, ok):
            real_answer(turn, ident, ok)
            if walk.faulty == "interrupt-kills" and not ok and not walk.task.cancelling():
                walk.task.cancel()

        def end_tree(tree, keep=()):
            if walk.faulty == "tool-survives":
                return
            real_end_tree(tree, keep)

        async def subprocess_exec(*command, **kwargs):
            walk.app = QueuedApp(walk.rng) if walk.queues else SteeredApp()
            return walk.app.proc

        async def to_thread(f, *a, **k):
            return f(*a, **k)

        driver.ANTIGRAVITY_IDLE_SETTLE = 0
        if walk.faulty == "held-behind-agents":
            driver.QUEUES = set()   # the driver before 2026-12-02: nothing written into the turn once its prompt ends
        driver.Turn.__init__, driver.Turn.run, driver.Turn.steered_end = init, run, steered_end
        driver.Turn.reaped, driver.Turn.steer_answer = reaped, steer_answer
        driver.reap, driver.end_tree = reap, end_tree
        driver.os = Signals(self)
        driver.emit = self.emit
        driver.enrolled = lambda home, harness: "receipt"
        driver.home_for = lambda harness, account, create=False: self.room
        driver.process_env = lambda harness, home, *, conversation=False: {}
        driver.harness_tree = lambda pid: {TOOL_PID: TOOL_PID} if walk.tool else {}
        codex_account.personal_email = lambda account: None
        asyncio.create_subprocess_exec = subprocess_exec
        asyncio.to_thread = to_thread

        @contextlib.asynccontextmanager
        async def no_tools(*a, **k):
            yield self.room, str(self.room / "no-socket")

        import nexus_rpc.project_tools
        nexus_rpc.project_tools.project_tools = no_tools

    # ---- The steps ----

    def agents(self):
        t = self.turn
        if t is None or t.children == 0 or not hasattr(t, "agents"):
            return []
        return sorted(a.removeprefix("thread-") for a in t.agents.running)

    def choices(self):
        """The steps the model allows from here, each with its weight."""
        d, c = self.d(), []
        if self.s_turn == "idle":
            c += [(("start", ""), 4)]
        if self.queue < MAX_QUEUE:
            c += [(("queue", ""), 1)]
        if d == "working" or (self.queues and d == "ending" and self.app is not None and self.app.running() is not None):
            c += [(("tool", ""), 2)] if not self.tool else []
        if d == "working":
            c += [(("complete", ""), 3)] if not self.tool else []
            fresh = [a for a in AGENTS if a not in self.spawned]
            c += [(("spawn", fresh[0]), 1)] if fresh and self.turn.children == 0 and not self.queues else []
        if self.tool:
            c += [(("tool-ends", ""), 2)]
        # A sub-agent ends while the driver reads the harness's events: in its turn, or on the host kept for it after
        # (Turn.idle). Turn.steered_end leaves the events it reads for the next reader, so an end then counts later.
        if d in ("working", "idle"):
            c += [(("agent-ends", a), 1) for a in self.agents()]
        if self.s_turn == "running" and self.written < MAX_QUEUE:
            c += [(("steer", ""), 4)]
        if self.queues and self.app is not None and self.app.alive and d in ("working", "ending"):
            # The steer agy runs is answered (once its sub-agents end); one behind it may be refused.
            running = self.app.running()
            c += [(("answer", str(running)), 3)] if running is not None and d == "ending" and not self.tool else []
            c += [(("refuse", str(ident)), 1) for ident in self.app.steers if ident != running]
        elif self.app is not None and self.app.alive and d in ("working", "ending"):
            for ident in sorted(self.app.steers):
                c += [(("accept", str(ident)), 3), (("refuse", str(ident)), 1)]
        if self.s_turn == "running" and not self.asked:
            c += [(("press", ""), 1)]
        if self.asked:
            c += [(("arrive", ""), 3)]
        return c

    async def step(self, op, a):
        self.pending = (op, a)
        if op == "start":
            self.s_turn = "running"
            wake = self.woke and self.queue == 0
            if self.queue > 0:
                self.queue -= 1
            self.woke = False
            self.last += 1
            msg = {"kind": "send", "turn": self.last, "prompt": f"Prompt {self.last}"}
            if wake:
                msg["wake"] = True
            self.feed(msg)
        elif op == "queue":
            self.queue += 1
        elif op == "tool":
            self.tool = True
            if self.queues and self.app is not None:
                self.app.start_tool()
        elif op == "tool-ends":
            self.tool = False
            if self.queues and self.app is not None:
                self.app.end_tool()
        elif op == "complete":
            if self.queues:
                self.app.complete()
            else:
                self.app.end_turn("completed")
        elif op == "spawn":
            self.spawned.add(a)
            self.app.spawn(a)
        elif op == "agent-ends":
            self.app.finish(a)
        elif op == "steer":
            self.ident += 1
            self.written += 1
            self.feed({"kind": "steer", "turn": self.last, "id": self.ident, "text": f"Steer {self.ident}"})
        elif op in ("accept", "refuse", "answer") and self.queues:
            self.app.reply(int(a), op != "refuse")
        elif op in ("accept", "refuse"):
            self.app.answer(int(a), op == "accept")
        elif op == "press":
            self.asked = True
        elif op == "arrive":
            self.asked = False
            self.queue = 0      # the person's stop is the blank slate: the queue is dropped (TurnStop.tla Arrive)
            if self.s_turn == "running":
                self.s_turn = "stopping"
                self.feed({"kind": "stop", "turn": self.last})
        await self.settle()
        self.flush()

    async def main(self):
        asyncio.get_running_loop().time = Clock()
        self.spawned = set()
        self.install()
        self.start_driver()
        await self.settle()
        for _ in range(self.steps):
            c = self.choices()
            if not c:
                break
            op, a = self.rng.choices([step for step, _ in c], [w for _, w in c])[0]
            await self.step(op, a)
        self.over = True
        self.reader.feed_eof()
        await self.settle()
        await asyncio.gather(self.serving, return_exceptions=True)


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    return json.dumps(value)


FIELDS = ("op", "turn", "asked", "driver", "harness", "tool", "queue", "agents", "inbox", "flight", "refused",
          "running")


def write(records, out, queues=False):
    rows = ["[" + ", ".join(f"{k} |-> {tla(r[k])}" for k in FIELDS) + "]" for r in records]
    Path(out).write_text(
        "------------------------- MODULE TurnStopTraceData -------------------------\n"
        "\\* Written by drivers/rpc/turn_walk.py: a trace of the real rpc driver's turn, steering and stop, for\n"
        "\\* TurnStopTrace.tla.\n"
        f"TraceMaxQueue == {MAX_QUEUE}\n"
        f"TraceQueues == {tla(queues)}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    logging.disable(logging.WARNING)     # the fake app server has no model catalog (backends.refresh_choices says so)
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty, harness = None, "codex"
    for arg in sys.argv[4:]:
        if arg == "--antigravity":
            harness = "antigravity"
        elif arg.removeprefix("--faulty-") in FAULTS and arg.startswith("--faulty-"):
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"turn_walk.py: unknown argument {arg}")
    if seed > 100 or faulty in ("held-behind-agents", "steer-during-tool"):
        harness = "antigravity"     # how tests/driver/CMakeLists.txt asks for it: tlc.cmake passes a seed and a fault
    # Concurrent walks each play a separate server and account; their model-discovery locks are separate too.
    with (tempfile.TemporaryDirectory(dir=Path(out).resolve().parent) as room,
          patch.dict("os.environ", NEXUS_CATALOG_DIR=str(Path(room) / "catalogs"))):
        walk = Walk(seed, steps, faulty, Path(room), harness)
        loop = asyncio.new_event_loop()
        try:
            loop.run_until_complete(walk.main())
        finally:
            loop.close()
    write(walk.records, out, walk.queues)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    print(json.dumps({"records": len(walk.records), "steps": kinds}, sort_keys=True))


if __name__ == "__main__":
    main()
