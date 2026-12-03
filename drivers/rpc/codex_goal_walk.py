"""Seeded model binding for Turn.push_steers, Rpc.read, CodexGoal.answer and codex_prompt.

The harness supplies goal receipts, root notices and a turn ID when one exists. Each
trace row records the requests the real driver wrote since the previous action.
"""
import argparse
import asyncio
from collections import Counter
from contextlib import nullcontext
import json
from pathlib import Path
import random
from types import SimpleNamespace
from unittest.mock import AsyncMock, patch

from nexus_rpc import backends, driver
from nexus_rpc.codex_goal import CodexGoal
from test_codex_goal import ACTIVE_SNAPSHOT, Pipe
from tool_link_walk import tla


class Harness(Pipe):
    def __init__(self):
        super().__init__()
        self.finished = False

    def write(self, line):
        super().write(line)
        msg = self.sent[-1]
        if msg["method"] == "thread/turns/list":
            self.result(msg["id"], {"data": [], "nextCursor": None})
        elif msg["method"] == "turn/start":
            self.result(msg["id"], {"turn": {"id": "ordinary"}})
            self.complete_turn("ordinary")
        elif msg["method"] == "turn/steer":
            if self.finished:
                self.give({"id": msg["id"], "error": {"code": -32600, "message": "no active turn to steer"}})
            else:
                self.result(msg["id"], {"turnId": "native"})
                self.complete_turn("native")


class Walk:
    def __init__(self, seed, fault):
        self.rng = random.Random(seed)
        self.records = []
        self.fault = fault
        self.reset()

    def reset(self):
        self.pipe = Harness()
        self.rpc = driver.Rpc(self.pipe)
        args = SimpleNamespace(harness="codex", cwd=".", model="codex", effort="low")
        self.turn = driver.Turn(args, "Next question.", 1)
        self.turn.sid = "parent"
        self.turn.session_model = "codex"
        self.turn.agents = backends.CodexAgents("parent")
        self.turn.codex_goal = self.rpc.goal = CodexGoal("parent", lambda *args, **fields: None)
        if self.fault == "stale":
            # Model an acknowledgement applied with the current revision instead of its request's revision.
            answer = self.turn.codex_goal.answer
            self.turn.codex_goal.answer = lambda method, result, old: answer(method, result, self.turn.codex_goal.revision)
        self.next_id = 1
        self.record("reset")

    def record(self, op, value=""):
        methods = {"thread/goal/set": "active", "thread/goal/clear": "cleared",
                   "turn/steer": "steer", "turn/start": "start"}
        self.records.append({
            "op": op, "value": value,
            "native": ("idle" if self.turn.adopt is None else "finished" if self.pipe.finished else "active"),
            "pending": ["cleared" if text == "/goal clear" else "active" for _, text in self.turn.steers],
            "inFlight": len(self.turn.flight),
            "shown": self.turn.codex_goal.last[0] if self.turn.codex_goal.last else "unknown",
            "sent": [methods[m["method"]] for m in self.pipe.sent if m["method"] in methods],
        })
        self.pipe.sent.clear()

    async def offer(self, value):
        ident = self.next_id
        self.next_id += 1
        self.turn.goal_steers.add(ident)
        self.turn.take_steer(ident, "/goal clear" if value == "cleared" else "/goal Local wire fixture")
        if self.fault == "flight":
            self.turn.codex_goal.steer = None
        await self.turn.steering(self.rpc, "turn/steer", lambda text: {"input": [backends.text(text)]})
        self.record("offer", value)

    async def read(self):
        # Goal notices and replies are routed internally. The marker returns control to the walk.
        self.pipe.event("walk/read-complete", {})
        await self.rpc.event()

    async def notice(self, value):
        if value == "active":
            self.pipe.event("thread/goal/updated", {"threadId": "parent", **ACTIVE_SNAPSHOT})
        else:
            self.pipe.event("thread/goal/cleared", {"threadId": "parent"})
        await self.read()
        self.record("notice", value)

    async def answer(self, accepted):
        ident, text = self.turn.steers[0]
        reply_id = driver.STEER + str(ident)
        if accepted:
            self.pipe.result(reply_id, {"cleared": True} if text == "/goal clear" else ACTIVE_SNAPSHOT)
        else:
            self.pipe.give({"id": reply_id, "error": {"code": -32000, "message": "refused"}})
        await self.read()
        self.record("answer", "accepted" if accepted else "refused")

    async def native_start(self):
        self.pipe.finished = False
        self.pipe.event("turn/started", {"threadId": "parent", "turn": {"id": "native", "status": "inProgress"}})
        await backends.codex_idle(self.rpc, self.turn)
        self.record("native-start")

    def native_finish(self):
        self.pipe.finished = True
        self.pipe.complete_turn("native")
        self.record("native-finish")

    async def send(self):
        self.turn.renew("Next question.", self.turn.number + 1, False)
        native = self.turn.adopt is not None
        fault = nullcontext()
        if native and self.fault == "native":
            # Lose the native start already read by the idle reader.
            self.turn.adopt = None
        if not native and self.turn.codex_goal.active and self.fault == "fallback":
            # The old reader waited for an unpromised native turn until its timeout.
            fault = patch.object(backends, "codex_goal_turn_id", AsyncMock(side_effect=TimeoutError))
        with fault:
            try:
                await backends.codex_prompt(self.rpc, self.turn)
            except TimeoutError:
                if self.fault != "fallback":
                    raise
        self.record("send")

    async def run(self, steps):
        # A witness prefix gives each reversed check a subject on every seed.
        await self.offer("active")
        await self.offer("cleared")
        await self.notice("cleared")
        await self.answer(True)
        await self.answer(False)
        # Reset even in a faulty walk, whose queue may have diverged by now.
        self.reset()
        # Codex confirms the active goal without starting work; a later start is a separate wire action.
        await self.offer("active")
        await self.answer(True)
        await self.send()
        await self.native_start()
        await self.send()
        await self.native_start()
        self.native_finish()
        await self.send()
        self.reset()
        while len(self.records) < steps:
            options = ["notice", "reset"]
            if len(self.turn.steers) < 3:
                options += ["offer"] * 3
            if self.turn.steers:
                options += ["answer"] * 3
            else:
                options += ["send", "native-start"] * 2
            if self.turn.adopt is not None:
                options = ["send"] if self.pipe.finished else ["send", "native-finish"]
            choice = self.rng.choice(options)
            active = self.rng.choice((True, False))
            if choice == "reset":
                self.reset()
            elif choice == "send":
                await self.send()
            elif choice == "native-start":
                await self.native_start()
            elif choice == "native-finish":
                self.native_finish()
            elif choice == "answer":
                await self.answer(active)
            else:
                await getattr(self, choice)("active" if active else "cleared")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("seed", type=int)
    parser.add_argument("steps", type=int)
    parser.add_argument("output", type=Path)
    for fault in ("flight", "stale", "native", "fallback"):
        parser.add_argument("--faulty-" + fault, dest="fault", action="store_const", const=fault)
    args = parser.parse_args()
    async def run():
        with patch.object(driver, "emit"), patch.object(asyncio.get_running_loop(), "time", return_value=1000.0):
            walk = Walk(args.seed, args.fault)
            await walk.run(args.steps)
            return walk

    walk = asyncio.run(run())
    rows = ",\n".join(tla(row) for row in walk.records)
    args.output.write_text("--------------------- MODULE CodexGoalDriverTraceData ---------------------\n"
                           f"Trace == <<\n{rows}\n>>\n=============================================================================\n")
    print(json.dumps(Counter(row["op"] for row in walk.records), sort_keys=True))


if __name__ == "__main__":
    main()
