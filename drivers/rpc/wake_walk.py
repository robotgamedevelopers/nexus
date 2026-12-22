"""Drives the real rpc driver's wake (nexus_rpc.driver: serve, Turn.run, Turn.idle, Turn.release; nexus_rpc.backends:
codex, codex_prompt, codex_idle, codex_gather, CodexAgents) with a seeded random walk, and writes its trace as a TLA+
module (RpcWakeTraceData.tla) for models/RpcWakeTrace.tla, under which TLC checks that the trace is a behaviour of
models/RpcWake.tla.

    python3 wake_walk.py <seed> <steps> <out.tla> [--faulty-running-only | --faulty-reap | --faulty-no-busy |
                                                   --faulty-repeat-notes | --faulty-refusal-reaps |
                                                   --faulty-recover-ends]

The walk plays Codex's app server in this process, as recorded (fixtures/codex-0.167.2-subagent-*.json): the AI's
turns, sub-agents spawned in them (subAgentActivity started), each one's own thread completing with its result or its
work interrupted (subAgentActivity interrupted), the AI's wait_agent call (collabAgentToolCall wait), the turn
completing, or failing with the app server up (a provider's refusal of the turn: turn-refused), and the app server
closing. It plays the server too, by nexus-server's rules for a wake (Supervisor::receive), a stop (Supervisor::stop)
and the recovery a turn's error owes (Supervisor::recover: the go-on prompt, and the idle driver ended only when it
keeps no host), reading the driver's lines one at a time; and the person, who types and stops. The driver's crash is its stdin closing
(serve's end, as when the server ends it), and the server then starts a new one. Each step is one record: the step,
its agent, and the driver's state after it (no host, a turn, a host kept and read, a host kept after a wake), whether
it is up, the agents it counts as running, the results it holds, the count it last wrote, its last busy line (Turn.busy), and its
lines not yet read. A wake the
driver writes on its own is a record of its own after the step that led to it.

It is a pure function of its arguments: its random numbers come from the seed, its clock is the event loop's, which
only the walk moves (to pass Turn.idle's grace), and nothing leaves the process: no harness, no socket, no network.

--faulty-running-only walks the driver of #217, which gathered no result of an agent that ended inside a turn (so it
kept the host only while one ran); --faulty-reap the driver before #214, which reaped the host at every turn's end;
--faulty-no-busy the driver before the busy line, which left a kept host unsaid (Turn.say_busy); --faulty-repeat-notes
the server of 2026-12-05 to 12-08, whose wake's turn with friend notes ready was a plain send whose prompt named the
wake's results again before the notes (Supervisor::writeNext without its notes-only send); --faulty-refusal-reaps the
driver before 2026-12-18, which reaped the host at a turn the harness refused alone (Failure.turn_only unread); and
--faulty-recover-ends the server before 2026-12-18, whose recovery ended the idle driver whatever host it kept.
TLC must reject each one's trace with TraceMatches violated: the binding can fail.
"""

import argparse
import asyncio
import contextlib
import json
import logging
import random
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

from nexus_rpc import backends, codex_account, driver

AGENTS = [f"a{i}" for i in range(1, 41)]
MAX_PROMPT = 400
MAX_STOP = 60
SID = "provider-session"


class Clock:
    def __init__(self):
        self.now = 0.0

    def __call__(self):
        return self.now


class Stdin:
    """The harness's stdin as the driver writes it: each line goes to the fake app server."""

    def __init__(self, app):
        self.app = app
        self.closed = False

    def write(self, data):
        for line in data.decode().splitlines():
            if line.strip():
                self.app.request(json.loads(line))

    async def drain(self):
        pass

    def close(self):
        self.closed = True


class Proc:
    pid = 999999

    def __init__(self, app):
        self.app = app
        self.stdin = Stdin(app)
        self.stdout = asyncio.StreamReader()
        self.returncode = None

    async def communicate(self):
        self.end()
        return b"", b""

    def end(self):
        if self.returncode is None:
            self.returncode = 0
            self.stdout.feed_eof()
            self.app.alive = False


class App:
    """Codex's app server: answers the driver's calls, and writes what the walk tells it to."""

    def __init__(self):
        self.alive = True
        self.proc = Proc(self)
        self.tid = None         # the parent's turn in progress
        self.turns = 0

    def send(self, obj):
        if self.alive:
            self.proc.stdout.feed_data((json.dumps(obj) + "\n").encode())

    def event(self, method, **params):
        self.send({"method": method, "params": params})

    def request(self, msg):
        if "id" not in msg or "method" not in msg or msg["id"] == -1:
            if msg.get("method") == "turn/interrupt":
                self.tid = None
            return
        m, p = msg["method"], msg.get("params") or {}
        result = None
        if m == "initialize":
            result = {}
        elif m == "account/read":
            result = {"account": {"type": "chatgpt", "email": "walk@example.invalid", "planType": "plus"}}
        elif m in ("thread/start", "thread/resume"):
            result = {"approvalPolicy": "never", "activePermissionProfile": {"id": Provider.PROFILE},
                      "cwd": p.get("cwd"), "runtimeWorkspaceRoots": p.get("runtimeWorkspaceRoots"),
                      "thread": {"id": SID}}
        elif m == "turn/start":
            self.turns += 1
            self.tid = f"t{self.turns}"
            self.prompt = p["input"][0]["text"]
            result = {"turn": {"id": self.tid}}
        if result is None:
            self.send({"id": msg["id"], "error": {"code": -32601, "message": "not here"}})
        else:
            self.send({"id": msg["id"], "result": result})

    # What the walk makes the harness do.
    def spawn(self, a):
        self.event("item/completed", threadId=SID, turnId=self.tid, item={
            "type": "subAgentActivity", "kind": "started", "agentThreadId": f"thread-{a}", "agentPath": f"/root/{a}"})

    def finish(self, a):
        self.event("turn/completed", threadId=f"thread-{a}", turn={
            "id": f"turn-{a}", "status": "completed", "items": [{"type": "agentMessage", "text": f"RESULT-{a}"}]})
        self.event("item/completed", threadId=SID, turnId=self.tid, item={
            "type": "subAgentActivity", "kind": "completed", "agentThreadId": f"thread-{a}", "agentPath": f"/root/{a}"})

    def interrupt(self, a):
        self.event("item/completed", threadId=SID, turnId=self.tid, item={
            "type": "subAgentActivity", "kind": "interrupted", "agentThreadId": f"thread-{a}", "agentPath": f"/root/{a}"})

    def wait(self):
        self.event("item/completed", threadId=SID, turnId=self.tid, item={
            "type": "collabAgentToolCall", "tool": "wait", "id": "call-wait", "status": "completed",
            "agentsStates": {}, "receiverThreadIds": [], "senderThreadId": SID})

    def end_turn(self, status):
        tid, self.tid = self.tid, None
        self.event("turn/completed", threadId=SID, turn={"id": tid, "status": status})

    def close(self):
        self.proc.end()


class Provider:
    PROFILE = "nexus-chat"

    @staticmethod
    def chat_command(binary, home, cwd, **options):
        return [binary]


class Walk:
    def __init__(self, seed, steps, faulty, room):
        self.rng = random.Random(seed)
        self.notes_rng = random.Random(seed + 1000)   # whether friend notes are ready (its own, so other draws hold)
        self.steps = steps
        self.faulty = faulty
        self.room = room
        self.records = []
        # The driver.
        self.lines = []             # its lines the server has not read: the trace's dq
        self.reader = None
        self.serving = None
        self.turn = None            # its latest Turn
        self.app = None             # the app server of its host
        self.running_turn = False   # Turn.run runs
        self.idling = False         # Turn.idle runs
        self.activity = 0
        self.up = True
        self.spawned = set()
        # The server and the person.
        self.sq = []
        self.s_open = False
        self.s_count = 0
        self.s_busy = False
        self.prompts = 0
        self.waiting = 0
        self.stops = 0
        self.owe = False            # a recovery owed for work: the last done read was an error's
        self.last = 0               # the last turn number written to this driver
        self.next_turn = 1

    # ---- What the code is, seen from outside ----

    def d(self):
        if not self.up:
            return "none"
        if self.running_turn:
            return "turn"
        if self.turn is not None and self.turn.host is not None:
            return "watch" if self.idling else "woke"
        return "none"

    def run(self):
        if not self.up or self.turn is None or self.turn.host is None or not hasattr(self.turn, "agents"):
            return set()
        return {t.removeprefix("thread-") for t in self.turn.agents.running}

    def pend(self):
        if not self.up or self.turn is None or self.turn.host is None:
            return set()
        return {path.removeprefix("/root/") for path in self.turn.results}

    def children(self):
        return self.turn.children if self.up and self.turn is not None else 0

    def busy(self):
        return self.turn.busy if self.up and self.turn is not None else False

    def record(self, op, a="", d=None, notes=False):
        self.records.append({"op": op, "a": a, "notes": notes, "d": d or self.d(), "up": self.up,
                             "run": sorted(self.run()),
                             "pend": sorted(self.pend()), "children": self.children(), "busy": self.busy(),
                             "dq": list(self.lines), "sq": list(self.sq)})

    # ---- The driver's process ----

    def emit(self, kind, **fields):
        self.activity += 1
        if kind == "child-agents":
            self.lines.append(("count", fields["count"]))
        elif kind == "done":
            self.lines.append(("done", 1 if fields.get("outcome") == "error" else 0))
        elif kind == "wake":
            self.lines.append(("wake", 0))
        elif kind == "busy":
            self.lines.append(("busy", 1 if fields["busy"] else 0))

    async def settle(self):
        """Runs the loop until the driver and the app server are quiet: nothing ready for 64 rounds."""
        quiet, seen = 0, None
        while quiet < 64:
            await asyncio.sleep(0)
            now = (self.activity, len(self.lines))
            quiet = quiet + 1 if now == seen else 0
            seen = now

    def start_driver(self):
        args = argparse.Namespace(
            harness="codex", binary="/walk/codex", account="walk", cwd=str(self.room), project_root=None,
            limit=None, write_dir=[], keep_out=[], no_sandbox=True, bus_sender=None, git_alias=None, resume=None,
            model=None, effort=None, provider=Provider, work_routes=None, instructions="Walk.",
            account_home=self.room)
        self.reader = asyncio.StreamReader(limit=driver.LIMIT + 1)
        self.turn = None
        self.last = 0
        self.serving = asyncio.ensure_future(driver.serve(args, self.reader))

    def install(self):
        walk = self
        real_init, real_run, real_idle = driver.Turn.__init__, driver.Turn.run, driver.Turn.idle
        real_gather = backends.codex_gather

        def init(turn, *a, **k):
            real_init(turn, *a, **k)
            walk.turn = turn

        async def run(turn):
            walk.running_turn = True
            try:
                return await real_run(turn)
            finally:
                walk.running_turn = False

        async def idle(turn):
            walk.idling = True
            try:
                return await real_idle(turn)
            finally:
                walk.idling = False

        def gather(turn, agents, method, params):
            if walk.faulty == "running-only" and walk.running_turn:
                return
            real_gather(turn, agents, method, params)

        async def subprocess_exec(*command, **kwargs):
            walk.app = App()
            return walk.app.proc

        async def to_thread(f, *a, **k):
            return f(*a, **k)

        driver.Turn.__init__, driver.Turn.run, driver.Turn.idle = init, run, idle
        backends.codex_gather = gather
        driver.emit = self.emit
        driver.enrolled = lambda home, harness: "receipt"
        driver.home_for = lambda harness, account, create=False: self.room
        driver.process_env = lambda harness, home: {}
        driver.harness_tree = lambda pid: {}
        codex_account.personal_email = lambda account: None
        asyncio.create_subprocess_exec = subprocess_exec
        asyncio.to_thread = to_thread

        @contextlib.asynccontextmanager
        async def no_tools(*a, **k):
            yield self.room, str(self.room / "no-socket")

        import nexus_rpc.project_tools
        nexus_rpc.project_tools.project_tools = no_tools
        if self.faulty == "reap":
            driver.IDLE.pop("codex")
        if self.faulty == "no-busy":
            driver.Turn.say_busy = lambda turn, busy: None
        if self.faulty == "refusal-reaps":
            real_incomplete = backends.codex_incomplete

            def incomplete(*a, **k):
                failure = real_incomplete(*a, **k)
                failure.turn_only = False
                return failure
            backends.codex_incomplete = incomplete

    # ---- The steps ----

    def choices(self):
        """The steps the model allows from here, each with its weight."""
        d, run, pend = self.d(), self.run(), self.pend()
        c = []
        if self.up:
            if d == "turn":
                fresh = [a for a in AGENTS if a not in self.spawned]
                c += [(("spawn", fresh[0]), 3)] if fresh and len(run) < 3 else []
                c += [(("finish", a), 3) for a in sorted(run)]
                c += [(("interrupt", a), 1) for a in sorted(run)]
                c += [(("taken", ""), 2)] if pend else []
                c += [(("turn-end", ""), 3), (("turn-refused", ""), 1)]
            if d == "watch":
                c += [(("finish", a), 4) for a in sorted(run)]
                c += [(("interrupt", a), 2) for a in sorted(run)]
                c += [(("timeout", ""), 2)] if not run and not pend else []
                c += [(("host-closes", ""), 1)]
            if self.sq:
                c += [(("dread", ""), 6)]
            c += [(("crash", ""), 1)] if self.rng.random() < 0.1 else []
            if not self.s_open and self.waiting:
                c += [(("write", ""), 4)]
            if self.owe and not self.s_open:
                c += [(("recover", ""), 3)]
            if self.stops < MAX_STOP and (self.s_open or self.s_count or self.s_busy):
                c += [(("stop", ""), 1)]
        elif not self.lines:
            c += [(("restart", ""), 4)]
        if self.lines:
            c += [(("sread", ""), 6)]
        if self.prompts < MAX_PROMPT and not self.waiting:
            c += [(("type", ""), 2)]
        return c

    async def step(self, op, a):
        before = len(self.lines)
        notes = False
        ended = op == "crash"       # the driver's input closed: a crash, or the idle driver ended to recover
        if op == "spawn":
            self.spawned.add(a)
            self.app.spawn(a)
        elif op == "finish":
            self.app.finish(a)
        elif op == "interrupt":
            self.app.interrupt(a)
        elif op == "taken":
            self.app.wait()
        elif op == "turn-end":
            self.app.end_turn("completed")
        elif op == "turn-refused":
            self.app.end_turn("failed")
        elif op == "timeout":
            asyncio.get_running_loop().time.now += driver.IDLE_GRACE + 1
        elif op == "host-closes":
            self.app.close()
        elif op == "dread":
            kind, wake, _ = self.sq.pop(0)
            if kind == "send":
                self.last = self.next_turn
                self.next_turn += 1
                msg = {"kind": "send", "turn": self.last, "prompt": f"Prompt {self.last}"}
                if wake:
                    msg["wake"] = True
            else:
                msg = {"kind": "stop", "turn": self.last}
            self.reader.feed_data((json.dumps(msg) + "\n").encode())
        elif op == "crash":
            self.reader.feed_eof()
            self.sq = []
        elif op == "recover":
            self.owe, self.waiting = False, 1
            if self.faulty == "recover-ends" or not (self.s_count or self.s_busy):
                # The idle driver ended to recover (endQuietly: its input closed), as a crash ends it.
                self.reader.feed_eof()
                self.sq = []
                ended = True
        elif op == "restart":
            self.up, self.s_open, self.s_count, self.s_busy, self.sq = True, False, 0, False, []
            self.start_driver()
        elif op == "type":
            self.prompts += 1
            self.waiting = 1
        elif op == "write":
            self.s_open, self.waiting, self.owe = True, 0, False
            self.sq.append(("send", False, set()))
        elif op == "stop":
            self.stops += 1
            self.sq.append(("stop", False, None))
        elif op == "sread":
            kind, n = self.lines.pop(0)
            if kind == "count":
                self.s_count = n
            elif kind == "busy":
                self.s_busy = n == 1
            elif kind == "done":
                self.s_open = False
                self.owe = n == 1
            elif self.up and not self.s_open and not self.waiting:
                self.s_open, self.owe = True, False
                notes = self.notes_rng.random() < 0.5
                if notes:
                    # Friend notes ready: a plain send whose prompt is the notes alone (the driver gives the results
                    # it holds), or, from the faulty server, the wake's own words naming them before the notes.
                    self.sq.append(("send", False, self.pend() if self.faulty == "repeat-notes" else set()))
                else:
                    self.sq.append(("send", True, set()))
        await self.settle()
        if ended:
            await asyncio.gather(self.serving, return_exceptions=True)
            self.up = False
        new = self.lines[before:] if op != "sread" else []
        if ("wake", 0) in new:
            # The driver's own wake, after the step: the step's record is the state before it (its host read).
            at = before + new.index(("wake", 0))
            wake_lines, self.lines = self.lines, self.lines[:at]
            self.record(op, a, d="watch")
            self.lines = wake_lines
            self.record("wake")
        else:
            self.record(op, a, notes=notes)

    async def main(self):
        asyncio.get_running_loop().time = Clock()
        self.install()
        self.start_driver()
        await self.settle()
        for _ in range(self.steps):
            c = self.choices()
            if not c:
                break
            op, a = self.rng.choices([step for step, _ in c], [w for _, w in c])[0]
            await self.step(op, a)
        if self.up:
            self.reader.feed_eof()
            await self.settle()
            await asyncio.gather(self.serving, return_exceptions=True)


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, set):
        return "{" + ", ".join(tla(v) for v in sorted(value)) + "}"
    raise TypeError(value)


def write(records, out):
    rows = []
    for r in records:
        dq = ", ".join(f'[k |-> "{k}", n |-> {n}]' for k, n in r["dq"])
        sq = ", ".join(f'[k |-> "send", w |-> {tla(w)}, r |-> {tla(set(m))}]' if k == "send"
                       else '[k |-> "stop", w |-> FALSE]' for k, w, m in r["sq"])
        rows.append(f'[op |-> {tla(r["op"])}, a |-> {tla(r["a"])}, notes |-> {tla(r["notes"])}, d |-> {tla(r["d"])}, '
                    f'up |-> {tla(r["up"])}, '
                    f'run |-> {tla(set(r["run"]))}, pend |-> {tla(set(r["pend"]))}, children |-> {r["children"]}, '
                    f'busy |-> {tla(r["busy"])}, '
                    f'dq |-> <<{dq}>>, sq |-> <<{sq}>>]')
    Path(out).write_text(
        "-------------------------- MODULE RpcWakeTraceData --------------------------\n"
        "\\* Written by drivers/rpc/wake_walk.py: a trace of the real rpc driver's wake, for RpcWakeTrace.tla.\n"
        f"TraceAgents == {tla(set(AGENTS))}\nTraceMaxPrompt == {MAX_PROMPT}\nTraceMaxStop == {MAX_STOP}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    logging.disable(logging.WARNING)     # the fake app server has no model catalog (backends.refresh_choices says so)
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg in ("--faulty-running-only", "--faulty-reap", "--faulty-no-busy", "--faulty-repeat-notes",
                   "--faulty-refusal-reaps", "--faulty-recover-ends"):
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"wake_walk.py: unknown argument {arg}")
    # Concurrent walks each play a separate server and account; their model-discovery locks are separate too.
    with (tempfile.TemporaryDirectory(dir=Path(out).resolve().parent) as room,
          patch.dict("os.environ", NEXUS_CATALOG_DIR=str(Path(room) / "catalogs"))):
        walk = Walk(seed, steps, faulty, Path(room))
        loop = asyncio.new_event_loop()
        try:
            loop.run_until_complete(walk.main())
        finally:
            loop.close()
    write(walk.records, out)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    print(json.dumps({"records": len(walk.records), "steps": kinds}, sort_keys=True))


if __name__ == "__main__":
    main()
