"""Drives the real rpc driver's handling of a Muse AI's sub-agent roster across the restarts of its Muse host
(nexus_rpc.backends: muse_sweep, run at every host's start before any turn; muse_recovered, run on each of the
session's notifications in a turn and between turns; muse_close, MUSE_ENDED) with a seeded random walk, and writes its
trace as a TLA+ module (MuseRosterTraceData.tla) for models/MuseRosterTrace.tla, under which TLC checks that the trace
is a behaviour of models/MuseRoster.tla.

    python3 muse_roster_walk.py <seed> <steps> <out.tla> [--faulty-no-sweep | --faulty-pending-only]

The walk plays Muse (FakeMuse, in this process): its roster of sub-agents and the root's execution slots as Muse 1.4.25
keeps them (Aurora's session records of 2026-11-30: a slot is held by every row not resultReady or closed; a spawn
is refused root_capacity_exhausted while they are full; a host's stop ends every child's runtime and keeps the rows;
its recovery scan, after session/resume has answered, folds a row bound to a child session to recoveryPending and
passes over a deferred one), answering the driver's subagent/list and subagent/close as its MSP schema says. It plays
the AI too (a spawn, bound or deferred; a child's end with its result; a cancel) and the host's stop and start. Each
record is one step of MuseRoster.tla and the state after it; the driver's own steps (each close of its sweep, the
sweep's end, a close on a notice) are recorded as the code makes the calls.

It is a pure function of its arguments: its random numbers come from the seed, the coroutines run on an event loop
nothing else touches, and nothing leaves the process: no harness, no socket, no clock.

--faulty-no-sweep walks the driver before MuseRoster.tla, which did nothing at a host's start (NoSweepSpec);
--faulty-pending-only one that closes only the rows already recoveryPending (PendingOnlySpec). TLC must reject each
one's trace with TraceMatches violated: the binding can fail.
"""

import asyncio
import json
import logging
import random
import sys
from pathlib import Path

import served_tables  # noqa: F401 (the driver tables, served as the server serves them)
from nexus_rpc import backends

KIDS = [f"subagent-{i}" for i in range(1, 81)]
CAP = 3
MAX_RESTARTS = 1000     # MuseRoster.tla MaxRestarts: a bound the walk never reaches
SID = "provider-session"
FAULTS = ("no-sweep", "pending-only")
STATUS = {"live": "running", "ready": "resultReady", "pending": "recoveryPending", "closed": "closed"}


class FakeMuse:
    """Muse's roster and root pool, in this process. roster maps each child spawned to its status, abstracted as in
    MuseRoster.tla (live, ready, pending, closed); bound is the children bound to a child session, alive the ones
    whose runtime runs in the host that is up."""

    def __init__(self, cap, on_close=None):
        self.cap = cap
        self.roster = {}
        self.bound = set()
        self.alive = set()
        self.up = True
        self.notes = []         # recoveryPending notifications written and not yet read by the driver
        self.on_close = on_close
        self.on_list = None

    def held(self):
        return {k for k, s in self.roster.items() if s in ("live", "pending")}

    def control(self, k):
        s = self.roster[k]
        return ("running" if k in self.bound else "accepted") if s == "live" else STATUS[s]

    # ---- What the AI and the host do ----

    def spawn(self, k, bound):
        """subagent_spawn: admitted, or refused root_capacity_exhausted (False)."""
        assert self.up and k not in self.roster
        if len(self.held()) >= self.cap:
            return False
        self.roster[k] = "live"
        self.alive.add(k)
        if bound:
            self.bound.add(k)
        return True

    def finish(self, k):
        assert k in self.alive
        self.roster[k] = "ready"
        self.alive.discard(k)

    def cancel(self, k):
        assert k in self.alive
        self.roster[k] = "closed"
        self.alive.discard(k)

    def crash(self):
        self.up = False
        self.alive = set()
        self.notes = []

    def start(self):
        self.up = True

    def foldable(self):
        return sorted(k for k, s in self.roster.items() if s == "live" and k in self.bound and k not in self.alive)

    def fold(self, k):
        """The recovery scan: k's runtime is gone (runtime_restarted_without_live_child_handle)."""
        self.roster[k] = "pending"
        self.notes.append(("item/updated", {"sessionId": SID, "item": {
            "itemId": f"item-{k}", "kind": "subagent", "subagentId": k, "status": "inProgress",
            "controlStatus": "recoveryPending"}}))

    def resolves(self, k):
        """Whether a send or a cancel naming k reaches a runtime."""
        return k in self.alive

    # ---- The driver's calls ----

    async def call(self, method, params, **_):
        assert self.up and params.get("sessionId") == SID
        if method == "subagent/list":
            answer = {"subagents": [
                {"subagentId": k, "agentPath": f"main/{k}", "depth": 1, "controlStatus": self.control(k),
                 "resultReady": s == "ready"} for k, s in sorted(self.roster.items())]}
            if self.on_list:
                self.on_list(answer)
            return answer
        if method == "subagent/close":
            k = params.get("subagentId")
            assert isinstance(params.get("commandId"), str) and isinstance(params.get("reason"), str)
            if k not in self.roster:
                raise backends.Failure("muse: subagent/close: target_missing")
            if self.roster[k] in ("ready", "closed"):
                raise backends.Failure("muse: subagent/close: target_closed")
            self.roster[k] = "closed"
            self.alive.discard(k)
            if self.on_close:
                self.on_close(k)
            return {"commandId": params["commandId"], "status": "accepted"}
        raise backends.Failure(f"muse: {method}: method not found")


class Walk:
    def __init__(self, seed, steps, faulty):
        self.rng = random.Random(seed)
        self.steps = steps
        self.faulty = faulty
        self.muse = FakeMuse(CAP, on_close=self.closed)
        self.muse.on_list = self.listed_from
        self.records = []
        self.phase = "ready"
        self.listed = set()
        self.closing = None     # the driver step a close belongs to: sweep-close or notice-close
        self.restarts = 0
        self.unused = list(KIDS)

    def record(self, op, k="", b=False):
        m = self.muse
        self.records.append({
            "op": op, "k": k, "b": b, "roster": {x: m.roster.get(x, "none") for x in KIDS}, "bound": sorted(m.bound),
            "alive": sorted(m.alive), "host": m.up, "phase": self.phase if m.up else "down",
            "listed": sorted(self.listed), "restarts": self.restarts})

    def listed_from(self, answer):
        # The rows the code will close: those its own MUSE_ENDED does not end (patched by --faulty-pending-only).
        self.listed = {row["subagentId"] for row in answer["subagents"] if row["controlStatus"] not in backends.MUSE_ENDED}
        self.restarts += 1
        self.phase = "sweep"
        self.record("start")
        # Muse's recovery scan runs after session/resume answers: a row the code just read as running may fold now.
        if self.rng.random() < 0.3:
            self.fold_one()

    def closed(self, k):
        if self.closing == "sweep-close":
            self.listed.discard(k)
        self.record(self.closing, k)
        # Muse's recovery scan runs beside the driver's closes: a row may fold between two of them.
        if self.closing == "sweep-close" and self.rng.random() < 0.5:
            self.fold_one()

    def fold_one(self):
        ready = self.muse.foldable()
        if ready:
            k = self.rng.choice(ready)
            self.muse.fold(k)
            self.record("fold", k)

    def run(self, coroutine):
        loop = asyncio.new_event_loop()
        try:
            return loop.run_until_complete(coroutine)
        finally:
            loop.close()

    def host_start(self):
        m = self.muse
        m.start()
        if self.faulty == "no-sweep":
            self.restarts += 1
            self.phase = "ready"
            self.record("start")
            return
        self.closing = "sweep-close"
        self.run(backends.muse_sweep(m, SID))
        self.closing = None
        self.phase = "ready"
        self.record("sweep-done")

    def deliver(self):
        """The driver reads Muse's next notification in a turn or between turns (muse_turn, muse_idle)."""
        method, params = self.muse.notes.pop(0)
        if self.faulty == "no-sweep":
            return
        self.closing = "notice-close"
        self.run(backends.muse_recovered(self.muse, SID, method, params))
        self.closing = None

    def step(self):
        m = self.muse
        if not m.up:
            self.host_start()
            return
        # The host stops now and then, most often with children open (the restarts the model is about).
        choices = ["crash"] * (2 if m.held() else 1)
        if self.phase == "ready" and self.unused:
            choices += ["spawn"] * 6
        if m.alive:
            choices += ["finish"] * 3 + ["cancel"]
        if len(choices) < 4:
            choices += ["idle"] * 6     # nothing to spawn or end: the AI works on, and the host may stop later
        if m.foldable():
            choices += ["fold"] * 2
        if m.notes:
            choices += ["notice"] * 2
        what = self.rng.choice(choices)
        if what == "spawn":
            k, bound = self.unused[0], self.rng.random() < 0.7
            if m.spawn(k, bound):
                self.unused.pop(0)
                self.record("spawn", k, bound)
            else:
                self.record("reject")
        elif what == "finish":
            k = self.rng.choice(sorted(m.alive))
            m.finish(k)
            self.record("finish", k)
        elif what == "cancel":
            k = self.rng.choice(sorted(m.alive))
            m.cancel(k)
            self.record("cancel", k)
        elif what == "fold":
            self.fold_one()
        elif what == "notice":
            self.deliver()
        elif what == "idle":
            return
        else:
            m.crash()
            self.listed = set()
            self.record("crash")

    def main(self):
        ended = backends.MUSE_ENDED
        if self.faulty == "pending-only":
            backends.MUSE_ENDED = ended | {"accepted", "starting", "running", "closing"}
        try:
            while len(self.records) < self.steps:
                self.step()
        finally:
            backends.MUSE_ENDED = ended


def tla(value):
    if isinstance(value, bool):
        return "TRUE" if value else "FALSE"
    if isinstance(value, int):
        return str(value)
    if isinstance(value, str):
        return json.dumps(value)
    raise TypeError(value)


def tla_set(values):
    return "{" + ", ".join(tla(v) for v in sorted(values)) + "}"


def tla_fun(mapping):
    return "(" + " @@ ".join(f"{tla(k)} :> {tla(v)}" for k, v in sorted(mapping.items())) + ")"


def write(records, out):
    rows = []
    for r in records:
        rows.append(
            f"[op |-> {tla(r['op'])}, k |-> {tla(r['k'])}, b |-> {tla(r['b'])}, roster |-> {tla_fun(r['roster'])}, "
            f"bound |-> {tla_set(r['bound'])}, alive |-> {tla_set(r['alive'])}, host |-> {tla(r['host'])}, "
            f"phase |-> {tla(r['phase'])}, listed |-> {tla_set(r['listed'])}, restarts |-> {r['restarts']}]")
    Path(out).write_text(
        "------------------------- MODULE MuseRosterTraceData -------------------------\n"
        "\\* Written by drivers/rpc/muse_roster_walk.py: a trace of the real rpc driver's handling of a Muse roster\n"
        "\\* across host restarts, for MuseRosterTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceKids == {tla_set(KIDS)}\nTraceCap == {CAP}\nTraceMaxRestarts == {MAX_RESTARTS}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    logging.disable(logging.WARNING)     # a close refused (a row the sweep closed, folded after) is logged by design
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"muse_roster_walk.py: unknown argument {arg}")
    walk = Walk(seed, steps, faulty)
    walk.main()
    write(walk.records, out)
    kinds = {}
    for r in walk.records:
        kinds[r["op"]] = kinds.get(r["op"], 0) + 1
    print(json.dumps({"records": len(walk.records), "steps": kinds}, sort_keys=True))


if __name__ == "__main__":
    main()
