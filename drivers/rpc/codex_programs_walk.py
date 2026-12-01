"""Drives the real rpc driver's count of a Codex AI's background programs (nexus_rpc.backends: codex_programs,
CodexAgents.calls; nexus_rpc.driver: Turn.program) with a seeded random walk, and writes its trace as a TLA+ module
(CodexProgramsTraceData.tla) for models/CodexProgramsTrace.tla, under which TLC checks that the trace is a behaviour
of models/CodexPrograms.tla.

    python3 codex_programs_walk.py <seed> <steps> <out.tla> [--faulty-at-start]

The walk plays Codex's app server in this process, writing its notifications in the forms Codex 0.167.2 does
(fixtures/codex-0.167.2-background-program.json): a commandExecution item at item/started (inProgress) for each
command the AI's shell starts and at item/completed when it ends, within its call or after the call returned it
running; the thread's next step, a reasoning or agentMessage item/started, once none of its calls is still waiting;
and the thread's turn/completed. Two threads: the AI's own and one spawned agent's. The driver reads a notification
when the walk says (codex_programs, as codex_turn and codex_idle call it on each one). Each record is one step of
CodexPrograms.tla and the state after it: each command's phase, those whose call returned while they ran, the
notifications not yet read, and the driver's own calls and counted programs, read off the real CodexAgents and Turn.

It is a pure function of its arguments: its random numbers come from the seed, no clock, nothing leaves the process.

--faulty-at-start walks the driver before CodexPrograms.tla, which counted every command from its item/started
(AtStartSpec): TLC must reject its trace with TraceMatches violated: the binding can fail.
"""

import json
import random
import sys
from pathlib import Path

from nexus_rpc import backends, driver

ROOT = "provider-session"
KID = "agent-thread"
THREADS = {"root": ROOT, "kid": KID}
PER_THREAD = 6
MAX_QUEUE = 3
FAULTS = ("at-start",)


def at_start(turn, agents, method, params):
    """The driver before CodexPrograms.tla: every command counted from its item/started to its item/completed."""
    item = params.get("item")
    thread = params.get("threadId")
    if (method in ("item/started", "item/completed") and isinstance(item, dict)
            and item.get("type") == "commandExecution" and isinstance(item.get("id"), str)
            and isinstance(thread, str) and thread in agents.family):
        turn.program((thread, item["id"]), method == "item/started" and item.get("status") == "inProgress")


class Programs:
    """driver.Turn's state for its programs; Turn.program itself runs on it (its count line is RpcChildAgents')."""

    def __init__(self):
        self.programs = set()

    def child_agents(self, count=None):
        pass

    program = driver.Turn.program


def command(t, n):
    return (t, n)


def item_id(c):
    return f"{c[0]}-{c[1]}"


class Walk:
    def __init__(self, seed, steps, faulty):
        self.rng = random.Random(seed)
        self.steps = steps
        self.read = at_start if faulty == "at-start" else backends.codex_programs
        self.agents = backends.CodexAgents(ROOT)
        self.agents.family.add(KID)     # the spawned agent's thread (RpcChildAgents.tla's part)
        self.turn = Programs()
        self.cmds = [command(t, n) for t in sorted(THREADS) for n in range(1, PER_THREAD + 1)]
        self.phase = {c: "none" for c in self.cmds}
        self.yielded = set()
        self.hq = []        # the notifications not yet read: (note, method, params)
        self.taken = 0      # steps taken
        self.records = []

    def key(self, c):
        return (THREADS[c[0]], item_id(c))

    def back(self, key):
        thread = next(t for t, sid in THREADS.items() if sid == key[0])
        return command(thread, int(key[1].rsplit("-", 1)[1]))

    def record(self, op, c=("", 0), t=""):
        self.records.append({
            "op": op, "c": c, "t": t, "phase": dict(self.phase), "yielded": sorted(self.yielded),
            "hq": [note for note, _, _ in self.hq],
            "calls": sorted(self.back(k) for k in self.agents.calls),
            "counted": sorted(self.back(k) for k in self.turn.programs), "steps": self.taken})

    def write(self, note, method, params):
        self.hq.append((note, method, params))

    def item(self, c, status):
        return {"type": "commandExecution", "id": item_id(c), "command": "/bin/zsh -lc true", "status": status,
                "source": "unifiedExecStartup"}

    def step(self):
        can_write = len(self.hq) < MAX_QUEUE
        choices = []
        if can_write:
            choices += [("begin", c) for c in self.cmds if self.phase[c] == "none"] * 2
            choices += [("end", c) for c in self.cmds if self.phase[c] in ("call", "bg")] * 2
            for t in THREADS:
                if all(self.phase[c] != "call" for c in self.cmds if c[0] == t):
                    choices += [("sampled", t), ("turnend", t)]
        choices += [("yield", c) for c in self.cmds if self.phase[c] == "call"]
        if self.hq:
            choices += [("read", None)] * 4
        if not choices:
            return False
        op, arg = self.rng.choice(choices)
        if op == "read":
            note, method, params = self.hq.pop(0)
            self.read(self.turn, self.agents, method, params)
            self.record("read")
            return True
        self.taken += 1
        if op == "begin":
            self.phase[arg] = "call"
            self.write({"kind": "start", "c": arg, "t": arg[0]}, "item/started",
                       {"threadId": THREADS[arg[0]], "turnId": "t", "item": self.item(arg, "inProgress")})
            self.record("begin", arg)
        elif op == "end":
            self.phase[arg] = "ended"
            self.write({"kind": "end", "c": arg, "t": arg[0]}, "item/completed",
                       {"threadId": THREADS[arg[0]], "turnId": "t", "item": self.item(arg, "completed")})
            self.record("end", arg)
        elif op == "yield":
            self.phase[arg] = "bg"
            self.yielded.add(arg)
            self.record("yield", arg)
        elif op == "sampled":
            kind = self.rng.choice(backends.CODEX_SAMPLED)
            self.write({"kind": "sampled", "c": ("", 0), "t": arg}, "item/started",
                       {"threadId": THREADS[arg], "turnId": "t", "item": {"type": kind, "id": f"{kind}-{self.taken}"}})
            self.record("sampled", t=arg)
        else:
            self.write({"kind": "turnend", "c": ("", 0), "t": arg}, "turn/completed",
                       {"threadId": THREADS[arg], "turn": {"id": "t", "status": "completed", "items": []}})
            self.record("turnend", t=arg)
        return True

    def main(self):
        while len(self.records) < self.steps and self.step():
            pass


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    if isinstance(value, tuple):
        return "<<" + ", ".join(tla(v) for v in value) + ">>"
    if isinstance(value, dict):
        return "[" + ", ".join(f"{k} |-> {tla(v)}" for k, v in value.items()) + "]"
    raise TypeError(value)


def tla_set(values):
    return "{" + ", ".join(tla(v) for v in values) + "}"


def tla_seq(values):
    return "<<" + ", ".join(tla(v) for v in values) + ">>"


def tla_fun(mapping):
    return "(" + " @@ ".join(f"{tla(k)} :> {tla(v)}" for k, v in sorted(mapping.items())) + ")"


def write(walk, out):
    rows = []
    for r in walk.records:
        rows.append(
            f"[op |-> {tla(r['op'])}, c |-> {tla(r['c'])}, t |-> {tla(r['t'])}, phase |-> {tla_fun(r['phase'])}, "
            f"yielded |-> {tla_set(r['yielded'])}, hq |-> {tla_seq(r['hq'])}, calls |-> {tla_set(r['calls'])}, "
            f"counted |-> {tla_set(r['counted'])}, steps |-> {r['steps']}]")
    Path(out).write_text(
        "------------------------ MODULE CodexProgramsTraceData ------------------------\n"
        "\\* Written by drivers/rpc/codex_programs_walk.py: a trace of the real rpc driver's count of a Codex AI's\n"
        "\\* background programs, for CodexProgramsTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceThreads == {tla_set(sorted(THREADS))}\nTracePerThread == {PER_THREAD}\n"
        f"TraceMaxSteps == {max(1, walk.taken)}\nTraceMaxQueue == {MAX_QUEUE}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"codex_programs_walk.py: unknown argument {arg}")
    walk = Walk(seed, steps, faulty)
    walk.main()
    write(walk, out)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    counted = sum(1 for a, b in zip(walk.records, walk.records[1:]) if len(b["counted"]) > len(a["counted"]))
    print(json.dumps({"records": len(walk.records), "steps": kinds, "counted": counted}, sort_keys=True))


if __name__ == "__main__":
    main()
