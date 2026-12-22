"""Drives the real rpc driver's keeping of a Muse AI's sub-agent slots (nexus_rpc.spawn_slots.SpawnSlots;
nexus_rpc.backends: muse_slots, run on each of the session's notifications in a turn and between turns; muse_owed, run
at each turn's start; SpawnSlots.restart, run at each host's start) with a seeded random walk, and writes its trace as
a TLA+ module (SpawnSlotsTraceData.tla) for models/SpawnSlotsTrace.tla, under which TLC checks that the trace is a
behaviour of models/SpawnSlots.tla.

    python3 spawn_slots_walk.py <seed> <steps> <out.tla>
        [--faulty-deaf | --faulty-lost | --faulty-kept | --faulty-twice | --faulty-unseen]

The walk plays Muse in this process: its root slots as Muse 1.4.25 keeps them (CAP, the root's own among them; a
spawn admitted while one is free, refused root_capacity_exhausted while none is), the `subagent` items of the session
(accepted, then resultReady or closed), the `toolCall` item of a refused subagent_spawn, the `toolCall` item of a
subagent_spawn that failed with its admission conflict (spawn_slots.CONFLICT; constructed, as no such failure was
recorded), in a turn or with none open, the `toolCall` item of a
subagent_status, subagent_wait or subagent_cancel it answers target_missing for a child it no longer knows (which it
goes on counting against CAP until the host restarts), and its answer to each turn/steer the driver writes: taken in, or refused as by a turn that has ended. It plays the turns' starts and ends
and the host's restarts. Each record is one step of SpawnSlots.tla and the state after it, the driver's read off the
real SpawnSlots.

It is a pure function of its arguments: its random numbers come from the seed, the coroutines run on an event loop
nothing else touches, and nothing leaves the process: no harness, no socket, no clock.

--faulty-deaf walks the driver before SpawnSlots.tla, which read past a refusal (DeafSpec); --faulty-lost one that
says a slot is free only in a running turn and drops the line otherwise (LostSpec); --faulty-kept the driver before
Disown, which kept a child Muse answered target_missing among the holders (KeptSpec); --faulty-twice a driver that
says the stuck line at every spawn that fails with the conflict (TwiceSpec); --faulty-unseen the driver that owed the
stuck line at a host's start with no such failure seen (UnseenSpec). TLC must reject each one's trace with
TraceMatches violated: the binding can fail.
"""

import asyncio
import json
import logging
import random
import sys
from pathlib import Path
from types import SimpleNamespace

from nexus_rpc import backends, spawn_slots

SID = "walk-session"
TID = "walk-turn"
KIDS = ("k1", "k2", "k3")
CAP = 3
MAX_STEPS = 80
FAULTS = ("deaf", "lost", "kept", "twice", "unseen")


class Deaf(spawn_slots.SpawnSlots):
    """The driver before SpawnSlots.tla: a refused spawn passes unread."""

    def update(self, method, params):
        item = params.get("item") or {}
        if item.get("tool") == "subagent_spawn" and spawn_slots.REFUSAL in json.dumps(item):
            return None
        return super().update(method, params)


class Lost(spawn_slots.SpawnSlots):
    """A driver that keeps no line for a turn to come: a slot that frees with no turn to say it in is forgotten."""

    def told(self, said):
        self.refused = False


class Kept(spawn_slots.SpawnSlots):
    """The driver before Disown: a target_missing answer passes unread, and its child stays a holder."""

    def update(self, method, params):
        item = params.get("item") or {}
        if spawn_slots.disowned(method, item) is not None:
            return None
        return super().update(method, params)


class Twice(spawn_slots.SpawnSlots):
    """A driver that says the stuck line at every spawn that fails with the conflict, not once a host."""

    def update(self, method, params):
        if spawn_slots.conflicted(method, params.get("item")):
            self.stuck = "no"
        return super().update(method, params)


class Unseen(spawn_slots.SpawnSlots):
    """The driver of this change's third round: a new host owes the stuck line from its read of the session's log,
    with no spawn seen to fail."""

    def restart(self):
        super().restart()
        self.stuck = "owed"


class Muse:
    """Muse's answers to the driver's turn/steer: taken in when `take`, else refused as by a turn that has ended."""

    def __init__(self):
        self.take = True
        self.taken = []

    async def call(self, method, params):
        assert method == "turn/steer" and params["sessionId"] == SID and params["expectedTurnId"] == TID
        if not self.take:
            raise backends.Failure("The turn has ended.")
        self.taken.append(params["input"][0]["text"])
        return {}


class Walk:
    def __init__(self, seed, steps, faulty):
        self.rng = random.Random(seed)
        self.steps = steps
        self.muse = Muse()
        kind = {"deaf": Deaf, "lost": Lost, "kept": Kept, "twice": Twice,
                "unseen": Unseen}.get(faulty, spawn_slots.SpawnSlots)
        self.turn = SimpleNamespace(sid=SID, slots=kind(limit=CAP))
        self.held = set()       # Muse's holders
        self.gone = set()       # the children Muse answered target_missing for, which it still counts until a restart
        self.faulty = faulty
        self.in_turn = False
        self.taken = 0          # Spawn, Refuse, Conflict and Restart steps (MaxSteps)
        self.rare = False       # this step offers no first conflict of a host
        self.records = []

    def record(self, op, kid="", said=False, told=False):
        slots = self.turn.slots
        assert self.faulty == "kept" or set(slots.holders) == self.held, (slots.holders, self.held)
        self.records.append({"op": op, "kid": kid, "said": said, "told": told, "held": frozenset(slots.holders),
                             "refused": slots.refused, "notice": slots.notice, "inTurn": self.in_turn,
                             "steps": self.taken, "stuck": slots.stuck})

    async def notify(self, method, item):
        await backends.muse_slots(self.muse, self.turn, method, {"sessionId": SID, "item": item},
                                  TID if self.in_turn else None)

    def choices(self):
        out = []
        used = len(self.held) + 1
        if self.taken < MAX_STEPS:
            if used + len(self.gone) < CAP:
                out += [("spawn", k) for k in KIDS if k not in self.held and k not in self.gone] * 3
            if self.in_turn and used + len(self.gone) >= CAP:
                out += [("refuse", None)] * 6
            if not self.in_turn:
                out += [("restart", None)] * 2
            # A spawn that fails with Muse's admission conflict, in a turn or with none open: seldom, since the host
            # is stuck from then to its end, and the free-slot line's steps need hosts that are not.
            if self.turn.slots.stuck != "no" or not self.rare:
                out += [("conflict", None)]
        out += [("free", k) for k in sorted(self.held)] * 2
        if self.held:
            out.append(("disown", min(self.held)))
        out += [("finish", None)] if self.in_turn else [("start", None)] * 2
        return out

    async def step(self):
        self.rare = self.rng.random() < 0.6
        options = self.choices()
        if not options:
            return False
        op, kid = self.rng.choice(options)
        self.muse.take = self.rng.random() < 0.6
        before = len(self.muse.taken)
        if op == "spawn":
            self.taken += 1
            self.held.add(kid)
            await self.notify("item/started", {"kind": "subagent", "itemId": f"item-{kid}", "subagentId": kid,
                                               "agentPath": f"main/{kid}/1", "role": "worker",
                                               "objective": f"work {kid}", "controlStatus": "accepted",
                                               "status": "inProgress"})
        elif op == "refuse":
            self.taken += 1
            output = {"status": "rejected", "reason": "root_capacity_exhausted",
                      "capacity": {"scope": "root", "occupied": len(self.held) + 1, "limit": CAP}}
            await self.notify("item/completed", {"kind": "toolCall", "itemId": f"spawn-{self.taken}",
                                                 "tool": "subagent_spawn", "status": "failed",
                                                 "visibleOutput": json.dumps(output)})
        elif op == "conflict":
            self.taken += 1
            failure = "background task failed: " + spawn_slots.CONFLICT
            await self.notify("item/completed", {"kind": "toolCall", "itemId": f"spawn-{self.taken}",
                                                 "tool": "subagent_spawn", "status": "failed",
                                                 "failureReason": failure, "visibleOutput": "tool failed: " + failure})
        elif op == "free":
            self.held.discard(kid)
            ended = self.rng.choice(["resultReady", "closed"])
            await self.notify("item/updated", {"kind": "subagent", "itemId": f"item-{kid}", "subagentId": kid,
                                               "controlStatus": ended, "status": "inProgress"})
        elif op == "disown":
            self.held.discard(kid)
            self.gone.add(kid)
            tool = self.rng.choice(["subagent_status", "subagent_wait", "subagent_cancel"])
            answer = self.rng.choice([json.dumps({"status": "rejected", "reason": spawn_slots.MISSING}),
                                      json.dumps({"error": {"code": spawn_slots.MISSING}})])
            await self.notify("item/completed", {"kind": "toolCall", "itemId": f"{tool}-{kid}-{len(self.records)}",
                                                 "tool": tool, "status": "failed",
                                                 "args": json.dumps({"command_id": "c", "subagent_id": kid}),
                                                 "visibleOutput": answer})
        elif op == "start":
            self.in_turn = True
            await backends.muse_owed(self.muse, self.turn, TID)
        elif op == "finish":
            self.in_turn = False
        else:
            self.taken += 1
            self.held.clear()
            self.gone.clear()
            self.turn.slots.restart()
        said = any(line == spawn_slots.FREE for line in self.muse.taken[before:])
        told = sum(line == spawn_slots.stuck_line(CAP) for line in self.muse.taken[before:])
        assert told <= 1, "the stuck line was taken twice in one step"
        self.record(op, kid or "", said, told == 1)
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
    if isinstance(value, frozenset):
        return "{" + ", ".join(tla(v) for v in sorted(value)) + "}"
    if isinstance(value, dict):
        return "[" + ", ".join(f"{k} |-> {tla(v)}" for k, v in value.items()) + "]"
    raise TypeError(value)


def write(walk, out):
    rows = [tla(r) for r in walk.records]
    Path(out).write_text(
        "------------------------ MODULE SpawnSlotsTraceData ------------------------\n"
        "\\* Written by drivers/rpc/spawn_slots_walk.py: a trace of the real rpc driver's keeping of a Muse AI's\n"
        "\\* sub-agent slots, for SpawnSlotsTrace.tla.\n"
        "EXTENDS TLC\n"
        f"TraceKids == {tla(frozenset(KIDS))}\nTraceCap == {CAP}\nTraceMaxSteps == {MAX_STEPS}\n"
        "Trace == <<\n    " + ",\n    ".join(rows) + "\n>>\n"
        "=============================================================================\n")


def main():
    seed, steps, out = int(sys.argv[1]), int(sys.argv[2]), sys.argv[3]
    faulty = None
    for arg in sys.argv[4:]:
        if arg.startswith("--faulty-") and arg.removeprefix("--faulty-") in FAULTS:
            faulty = arg.removeprefix("--faulty-")
        else:
            raise SystemExit(f"spawn_slots_walk.py: unknown argument {arg}")

    logging.disable(logging.CRITICAL)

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
