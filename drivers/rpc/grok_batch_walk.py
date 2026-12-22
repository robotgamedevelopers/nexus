"""Drives the real rpc driver's Grok child batch (nexus_rpc.grok_batch: GrokBatchRunner's nexus_child_batch tool and
its children's ends, the turn's and host's ends by turn_end and host_end, and the batch ledger: save_ledger,
attach_ledger, restore and the sweep of left children) with a seeded random walk, and writes its trace as a TLA+ module
(GrokChildBatchTraceData.tla) for models/GrokChildBatchTrace.tla, under which TLC checks that the trace is a behaviour
of models/GrokChildBatch.tla.

    python3 grok_batch_walk.py <seed> <steps> <out.tla> [--faulty-<fault>]

The walk plays the AI (submits, a submit with no prompt, an id given again, cancels, and reads its status, whose task
lines it parses), the children (an injected executor per task, which the walk ends with a result or a failure, or
leaves waiting on a tool), the turn's host ending every way the driver ends it (turn_end, host_end, a conversation
change), and the driver process dying: the runner stops writing (a dead process writes nothing) and is dropped, some of
its children outliving it, and the next driver is a new runner on the same account home, bound to the same
conversation, whose sweep of left children is the walk's. Each record is one step of GrokChildBatch.tla and the state
after it: each task's state and reason (mapped to the model's: why_of), the queue, the stop latch, the batch sequence,
the children running, and what the AI last read.

It is a pure function of its arguments: its random numbers come from the seed, the runner's clock is a counter, the
ledger is written in a temporary directory beside the output, and nothing leaves the process.

Faults, each of which TLC must reject (TraceMatches violated): --faulty-no-persist, the driver before the ledger (a
restart keeps nothing); --faulty-silent-refuse, a refusal with no reason; --faulty-clear-reason, the driver before
turn_end, which told the children of a turn that ended in an error, or of a host that ended, "conversation cleared";
--faulty-no-sweep, a restore that leaves the old driver's children running; --faulty-malformed, the child session/new
the harness refuses for its params (2026-12-14); --faulty-cancel-unstarted, the runner before _launch_unstarted, whose
cancel refilled the queue in the state but started no child for the task it promoted (found by this trace check);
--faulty-finish-any-stop, the runner before 2026-12-17, which finished a task whose child's turn Grok cancelled.
"""

import asyncio
import contextlib
import json
import random
import re
import sys
import tempfile
from pathlib import Path
from unittest.mock import patch

from nexus_rpc import grok_batch

TASKS = [f"t{i}" for i in range(1, 121)]
CAP = 2
MAX_SUBMITS = 100000     # GrokChildBatch.tla MaxSubmits and MaxRestarts: bounds the walk never reaches
MAX_RESTARTS = 100000
CONVERSATION = "walk-conversation"
FAULTS = ("no-persist", "silent-refuse", "clear-reason", "no-sweep", "malformed", "cancel-unstarted", "finish-any-stop")
LINE = re.compile(r"^- (\S+) \[(\w+)\] batch=")
FAILED = "grok worker exited before answering"
PARAMS = str({"code": -32602, "message": "Invalid params", "data": "mcpServers[0]: missing field"})


def why_of(task):
    """The model's reason for the code's: what the task's reason says happened."""
    if task.state not in ("refused", "cancelled"):
        return ""
    r = task.reason
    if r == "missing or empty prompt":
        return "invalid"
    if r.startswith(f"worker failed: {grok_batch.WORKER_STOPPED}:"):
        return "stopped"
    if r.startswith("worker failed:"):
        return "params" if "Invalid params" in r else "failed"
    if r.startswith("lost:"):
        return "lost"
    if r.startswith("its Grok host ended:") or r == grok_batch.HOST_ENDED:
        return "host"
    return {"cancelled by parent": "user", grok_batch.STOPPED_BY_USER: "stop", grok_batch.DRIVER_STOPPED: "driver",
            grok_batch.TURN_FAILED: "error", grok_batch.CONVERSATION_CLEARED: "cleared", "": ""}.get(r, "other")


class Counter:
    def __init__(self):
        self.now = 1000.0

    def __call__(self):
        self.now += 0.5
        return self.now


class Walk:
    def __init__(self, seed, steps, faulty, home):
        self.rng = random.Random(seed)
        self.steps = steps
        self.faulty = faulty
        self.home = home
        self.clock = Counter()
        self.records = []
        self.futs = {}          # the children running: task id -> the future its executor awaits
        self.orphans = set()    # children a dead driver left running
        self.submitted = set()
        self.read = {t: "none" for t in TASKS}
        self.runner = None

    async def execute(self, task):
        fut = asyncio.get_running_loop().create_future()
        self.futs[task.id] = fut
        try:
            return await fut
        finally:
            if self.futs.get(task.id) is fut:
                del self.futs[task.id]

    def sweep(self, home):
        ended = len(self.orphans)
        self.orphans.clear()
        return ended

    async def boot(self):
        self.runner = grok_batch.GrokBatchRunner(
            max_subagents=16, executor=self.execute, clock=self.clock,
            sweep=None if self.faulty == "no-sweep" else self.sweep)
        self.runner.attach_ledger(self.home, CONVERSATION)
        if self.runner.swept is not None:
            await self.runner.swept

    async def settle(self):
        for _ in range(30):
            await asyncio.sleep(0)

    def mem(self):
        st = self.runner.state if self.runner else None
        return {t: (st.tasks[t].state if st and t in st.tasks else "none") for t in TASKS}

    def record(self, op, a=""):
        st = self.runner.state if self.runner else None
        up = st is not None
        self.records.append({
            "op": op, "a": a, "up": up,
            "mem": self.mem(),
            "why": {t: (why_of(st.tasks[t]) if up and t in st.tasks else "") for t in TASKS},
            "queue": [t for t in st.queue] if up else [],
            "stopped": st.stopped if up else False,
            "seq": st._batch_seq if up else 0,
            "procs": sorted(set(self.futs) | self.orphans),
            "read": dict(self.read),
        })

    def choices(self):
        """(op, the tasks it may take or [""], weight): an op is picked by its weight, then its task evenly."""
        if self.runner is None:
            return [("boot", [""], 1)]
        mem = self.mem()
        fresh = [t for t in TASKS if t not in self.submitted]
        running = [t for t in TASKS if mem[t] in ("working", "waiting")]
        c = [("read", [""], 0.6), ("crash", [""], 0.25),
             ("submit", fresh, 3.0), ("bad", fresh, 0.3), ("again", sorted(self.submitted), 0.3),
             ("wait", running, 1.0), ("finish", [t for t in running if t in self.futs], 3.0),
             ("refuse", [t for t in running if t in self.futs], 0.7),
             ("stopped", [t for t in running if t in self.futs], 0.7),
             ("cancel", [t for t in TASKS if mem[t] in ("queued", "working", "waiting")], 0.5)]
        c += [("end", [event], 0.12) for event in ("stop", "driver", "error", "host", "cleared")]
        return [(op, targets, w) for op, targets, w in c if targets]

    async def end(self, event):
        """The driver's ends of the host, each by one of the ways it reaches it (driver.Turn.run's finally: turn_end;
        Turn.release: host_end; Turn.run's bind on a conversation change: reconcile_clear)."""
        if event == "cleared":
            await self.runner.reconcile_clear()
            return
        by_turn = self.rng.random() < 0.5
        if self.faulty == "clear-reason" and event in ("error", "host"):
            await self.runner.reconcile_clear()     # the driver before turn_end
            return
        if event == "stop":
            how = grok_batch.turn_end("stopped", False) if by_turn else grok_batch.host_end(
                "the person stopped your turn", person=True, abandoned=False)
        elif event == "driver":
            how = grok_batch.turn_end(self.rng.choice(["ok", "error"]), True) if by_turn else grok_batch.host_end(
                "the person stopped your turn", person=False, abandoned=True)
        elif event == "error":
            how = grok_batch.turn_end("error", False)
        else:
            how = grok_batch.turn_end("ok", False) if by_turn else grok_batch.host_end(
                "its account was signed out", person=False, abandoned=False)
        await self.runner.end(how)

    def parse(self, text):
        for line in text.splitlines():
            m = LINE.match(line)
            if m and m.group(1) in self.read:
                self.read[m.group(1)] = m.group(2)

    async def step(self, op, a):
        r = self.runner
        if op == "submit":
            await r.handle_tool({"action": "submit", "limit": CAP, "tasks": [{"id": a, "prompt": f"work {a}"}]})
            self.submitted.add(a)
        elif op == "bad":
            await r.handle_tool({"action": "submit", "limit": CAP, "tasks": [{"id": a, "prompt": "  "}]})
            self.submitted.add(a)
        elif op == "again":
            await r.handle_tool({"action": "submit", "limit": CAP, "tasks": [{"id": a, "prompt": f"again {a}"}]})
        elif op == "wait":
            r._waiting(a, "running project_shell")
        elif op == "finish":
            self.futs[a].set_result(f"result of {a}")
        elif op == "refuse":
            self.futs[a].set_exception(RuntimeError(PARAMS if self.faulty == "malformed" else FAILED))
        elif op == "stopped":
            # The child's turn ended "cancelled" (Grok cancels it over a refused call): _run_grok_worker_acp raises.
            # finish-any-stop: the runner before 2026-12-17, which returned the child's text as its result.
            if self.faulty == "finish-any-stop":
                self.futs[a].set_result(f"First I'll read the sources for {a}.")
            else:
                self.futs[a].set_exception(RuntimeError(grok_batch.stopped_reason(
                    "cancelled", 0, ["nexus_project__project_shell"], f"First I'll read the sources for {a}.")))
        elif op == "cancel":
            await r.handle_tool({"action": "cancel", "task_id": a})
        elif op == "end":
            await self.end(a)
        elif op == "read":
            # The status lists 80 tasks and says how many more it left out, to be read by task_id: the AI does so.
            text = (await r.handle_tool({"action": "status"}))["content"][0]["text"]
            self.read = {t: "none" for t in TASKS}
            self.parse(text)
            if "more tasks omitted; filter by batch_id or task_id" in text:
                for t in TASKS:
                    if self.read[t] == "none":
                        self.parse((await r.handle_tool({"action": "status", "task_id": t}))["content"][0]["text"])
        elif op == "crash":
            # The process dies: it writes nothing more, and some of its children outlive it.
            outlive = {t for t in sorted(self.futs) if self.rng.random() < 0.5}
            r._save = lambda: None
            for job in list(r._jobs.values()):
                job.cancel()
            await self.settle()
            self.futs.clear()
            self.orphans |= outlive
            self.runner = None
        elif op == "boot":
            await self.boot()
        await self.settle()
        self.record(op, a)

    async def main(self):
        await self.boot()
        for _ in range(self.steps):
            c = self.choices()
            op, targets, _ = self.rng.choices(c, [w for _, _, w in c])[0]
            await self.step(op, self.rng.choice(targets))
        if self.runner is not None:
            self.runner._save = lambda: None
            for job in list(self.runner._jobs.values()):
                job.cancel()
            await self.settle()


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    raise TypeError(value)


def fn(mapping):
    return "(" + " @@ ".join(f"{tla(k)} :> {tla(v)}" for k, v in sorted(mapping.items())) + ")"


def write(records, out):
    rows = []
    for r in records:
        rows.append(
            f"[op |-> {tla(r['op'])}, a |-> {tla(r['a'])}, up |-> {tla(r['up'])}, mem |-> {fn(r['mem'])}, "
            f"why |-> {fn(r['why'])}, queue |-> <<{', '.join(tla(t) for t in r['queue'])}>>, "
            f"stopped |-> {tla(r['stopped'])}, seq |-> {r['seq']}, "
            f"procs |-> {{{', '.join(tla(t) for t in r['procs'])}}}, read |-> {fn(r['read'])}]")
    Path(out).write_text(
        "----------------------- MODULE GrokChildBatchTraceData -----------------------\n"
        "\\* Written by drivers/rpc/grok_batch_walk.py: a trace of the real rpc driver's Grok child batch, for\n"
        "\\* GrokChildBatchTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceTasks == {{{', '.join(tla(t) for t in TASKS)}}}\nTraceCap == {CAP}\n"
        f"TraceMaxSubmits == {MAX_SUBMITS}\nTraceMaxRestarts == {MAX_RESTARTS}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"grok_batch_walk.py: unknown argument {arg}")
    with contextlib.ExitStack() as stack:
        room = stack.enter_context(tempfile.TemporaryDirectory(dir=Path(out).resolve().parent))
        home = Path(room) / "account"
        home.mkdir(mode=0o700)
        stack.enter_context(contextlib.redirect_stderr(open("/dev/null", "w")))
        if faulty == "no-persist":
            stack.enter_context(patch.object(grok_batch, "save_ledger", lambda home, record: None))
        if faulty == "cancel-unstarted":
            stack.enter_context(patch.object(grok_batch.GrokBatchRunner, "_launch_unstarted", lambda self: None))
        if faulty == "silent-refuse":
            refuse = grok_batch.GrokBatchState.refuse

            def silent(self, task_id, reason, next_step=""):
                out = refuse(self, task_id, reason, next_step)
                self.tasks[task_id].reason = ""
                return out
            stack.enter_context(patch.object(grok_batch.GrokBatchState, "refuse", silent))
        walk = Walk(seed, steps, faulty, home)
        asyncio.run(walk.main())
    write(walk.records, out)
    kinds = {}
    for r in walk.records:
        key = r["op"] if r["op"] != "end" else f"end-{r['a']}"
        kinds[key] = kinds.get(key, 0) + 1
    lost = sum(1 for r in walk.records for w in r["why"].values() if w == "lost")
    print(json.dumps({"records": len(walk.records), "steps": kinds, "lost-seen": lost}, sort_keys=True))


if __name__ == "__main__":
    main()
