"""Generates cases.json, v1's expected behaviour for nexus_child_batch, by running that checkout's own code
(drivers/rpc: nexus_rpc.grok_batch, nexus_rpc.account_runtime) over scripted steps. Nothing here re-derives an output:
every "text", "isError", "reason" and "params" in cases.json is what that code answered.

Usage: python3 -I generate_v1.py <checkout>/drivers/rpc <out>/cases.json

The checkout is a git checkout. The header records its commit and its exact tag (v1.0.80 is
6f6b54693ddc3c9c67b915225ff9129fefcf192d). The checked-in cases.json is that output for tag v1.0.80.
A deliberate v2 difference belongs in overrides.json, not in a hand edit of cases.json.

Synthetic data only (invented task ids, labels, prompts, paths). No process, socket or network: the workers are
scripted (Scripted below, as the v1 tests' injected executors), the clock is a fake one, and the ledger is written in a
temporary home that is removed at the end."""

import asyncio
import json
import os
import sys
import tempfile
from pathlib import Path

RPC = Path(sys.argv[1]).resolve()
OUT = Path(sys.argv[2])
sys.path.insert(0, str(RPC))

from nexus_rpc import account_runtime, grok_batch  # noqa: E402

CONVERSATION = "conv-fixture-1"
CEILING = 16
CLOCK_START = 1000.0


class FakeClock:
    def __init__(self):
        self.now = CLOCK_START

    def __call__(self):
        return self.now


class Scripted:
    """A worker per task that runs until a step settles it: finish (its answer) or fail (the error it raised)."""

    def __init__(self):
        self.futures = {}
        self.started = []

    def future(self, tid):
        if tid not in self.futures:
            self.futures[tid] = asyncio.get_running_loop().create_future()
        return self.futures[tid]

    async def __call__(self, task):
        self.started.append(task.id)
        return await self.future(task.id)


async def drain():
    for _ in range(20):
        await asyncio.sleep(0)


def killed(runner):
    """The driver dying (SIGKILL): nothing more is written (as test_grok_batch.killed)."""
    runner._save = lambda: None
    for job in list(runner._jobs.values()):
        job.cancel()


class Rig:
    def __init__(self, home):
        self.home = home
        self.clock = FakeClock()
        self.swept = []
        self.runner = None
        self.worker = None
        self.start()

    def start(self):
        self.worker = Scripted()
        self.runner = grok_batch.GrokBatchRunner(max_subagents=CEILING, executor=self.worker, clock=self.clock,
                                                 sweep=self.swept.append)
        self.runner.attach_ledger(self.home, CONVERSATION)

    async def step(self, step):
        op = step["op"]
        if op == "call":
            answer = await self.runner.handle_tool(step["args"])
            await drain()
            step["isError"] = answer["isError"]
            step["text"] = answer["content"][0]["text"]
        elif op == "finish":
            self.worker.future(step["task"]).set_result(step["result"])
            await drain()
        elif op == "fail":
            self.worker.future(step["task"]).set_exception(RuntimeError(step["error"]))
            await drain()
        elif op == "tool_call":
            # A child's session/update tool_call (grok_batch._run_grok_worker_acp's on_waiting).
            self.runner._waiting(step["task"], f"running {step['title']}")
            await drain()
        elif op == "advance":
            self.clock.now += step["seconds"]
        elif op == "health":
            step["text"] = self.runner.state.health_line()
        elif op == "restart":
            killed(self.runner)
            await drain()
            before = len(self.swept)
            self.start()
            if self.runner.swept is not None:
                await self.runner.swept
            step["sweptOldWorkers"] = len(self.swept) > before
        elif op == "spoil_ledger":
            ledger = self.home / grok_batch.LEDGER_DIR / f"{CONVERSATION}.json"
            if step["how"] == "mode-0644":
                os.chmod(ledger, 0o644)
            elif step["how"] == "not-json":
                ledger.write_bytes(b"\x00not a ledger")
            else:
                raise ValueError(step["how"])
        elif op == "started":
            step["tasks"] = list(self.worker.started)
        else:
            raise ValueError(op)
        return step


def call(args):
    return {"op": "call", "args": args}


SCENARIOS = [
    {
        "name": "invalid-and-malformed-calls",
        "about": "Answers before any state: an unknown action, a submit with no tasks, too many, a bad limit.",
        "source": ["grok_batch.py:1109-1115", "grok_batch.py:185-195", "grok_batch.py:1120-1128"],
        "steps": [
            call({"action": "launch"}),
            call({}),
            call({"action": "submit", "tasks": []}),
            call({"action": "submit"}),
            call({"action": "submit", "tasks": [{"prompt": f"p{i}"} for i in range(257)]}),
            call({"action": "submit", "limit": 0, "tasks": [{"prompt": "p"}]}),
            call({"action": "submit", "limit": True, "tasks": [{"prompt": "p"}]}),
            call({"action": "status"}),
            call({"action": "results"}),
            call({"action": "cancel"}),
            {"op": "health"},
        ],
    },
    {
        "name": "refused-at-submit",
        "about": "Each entry refused at the submit says why and what to do: a duplicate id (in the batch and across "
                 "batches), an empty prompt, a blank id, an entry that is not an object; the good one starts.",
        "source": ["grok_batch.py:202-305", "grok_batch.py:1132-1135", "grok_batch.py:526-533"],
        "steps": [
            call({"action": "submit", "tasks": [
                {"id": "alpha", "label": "first job", "prompt": "count the files"},
                {"id": "alpha", "prompt": "the same id again"},
                {"id": "beta", "prompt": "   "},
                {"id": "  ", "prompt": "a blank id"},
                "not an object",
            ]}),
            call({"action": "submit", "tasks": [{"id": "alpha", "prompt": "once more"}]}),
            call({"action": "status", "batch_id": "b1"}),
            {"op": "started"},
        ],
    },
    {
        "name": "lifecycle-refill-finished-and-refused-child",
        "about": "A limit of 2 queues the third; a finished child keeps its result and its slot refills; a child "
                 "whose worker fails (Grok refusing its session/new) is reported refused with the worker's words.",
        "source": ["grok_batch.py:310-337", "grok_batch.py:355-377", "grok_batch.py:1041-1077",
                   "grok_batch.py:490-561", "grok_batch.py:563-576"],
        "steps": [
            call({"action": "submit", "limit": 2, "tasks": [
                {"id": "scan-1", "label": "scan repo one", "prompt": "list the modules", "host": "bench-a"},
                {"id": "scan-2", "label": "scan repo two", "prompt": "list the tests", "model": "grok-fixture-fast"},
                {"id": "scan-3", "prompt": "list the docs"},
            ]}),
            {"op": "started"},
            {"op": "tool_call", "task": "scan-1", "title": "project_shell"},
            call({"action": "status"}),
            {"op": "advance", "seconds": 2.5},
            {"op": "finish", "task": "scan-1", "result": "modules: alpha, beta"},
            {"op": "started"},
            {"op": "advance", "seconds": 1.5},
            {"op": "fail", "task": "scan-2", "error": "Invalid params: data did not match any variant of untagged "
                                                     "enum McpServer"},
            call({"action": "status", "includeResults": True}),
            call({"action": "results"}),
            {"op": "health"},
            {"op": "advance", "seconds": 1.0},
            {"op": "finish", "task": "scan-3", "result": "docs: one, two"},
            call({"action": "wait", "all": True, "timeoutSeconds": 5}),
            call({"action": "results", "task_id": "scan-3"}),
            {"op": "health"},
        ],
    },
    {
        "name": "cancel-keeps-finished",
        "about": "Cancel by task and by batch: a running child is stopped, a queued one is started by the refill, "
                 "and a finished result is kept.",
        "source": ["grok_batch.py:379-399", "grok_batch.py:1152-1161", "grok_batch.py:1036-1039"],
        "steps": [
            call({"action": "submit", "limit": 1, "tasks": [
                {"id": "c-1", "prompt": "first"}, {"id": "c-2", "prompt": "second"}, {"id": "c-3", "prompt": "third"},
            ]}),
            {"op": "advance", "seconds": 2.0},
            {"op": "finish", "task": "c-1", "result": "first done"},
            call({"action": "cancel", "task_id": "c-2"}),
            {"op": "started"},
            call({"action": "cancel", "batch_id": "b1"}),
            call({"action": "results"}),
        ],
    },
    {
        "name": "driver-restart-finished-kept-running-lost",
        "about": "The driver is killed and started again on the same conversation: finished and refused tasks keep "
                 "their result and reason; queued and running ones are cancelled as lost, with the reason and the "
                 "next step; the old driver's workers are looked for and ended; ids and batch numbers go on.",
        "source": ["grok_batch.py:59-62", "grok_batch.py:436-475", "grok_batch.py:963-991",
                   "grok_batch.py:578-582", "grok_batch.py:572-573", "test_grok_batch.py:360-402"],
        "steps": [
            call({"action": "submit", "limit": 3, "tasks": [
                {"id": "done-1", "label": "quick one", "prompt": "quick"},
                {"id": "run-1", "prompt": "long 1"},
                {"id": "run-2", "prompt": "long 2"},
                {"id": "queued-1", "prompt": "later"},
                {"id": "empty-1", "prompt": " "},
            ]}),
            {"op": "advance", "seconds": 3.0},
            {"op": "finish", "task": "done-1", "result": "done done-1"},
            {"op": "tool_call", "task": "run-2", "title": "project_shell"},
            call({"action": "submit", "tasks": [{"id": "queued-2", "prompt": "after"}]}),
            {"op": "advance", "seconds": 10.0},
            {"op": "restart"},
            call({"action": "status"}),
            call({"action": "results"}),
            call({"action": "wait", "all": True, "timeoutSeconds": 1}),
            {"op": "health"},
            call({"action": "submit", "tasks": [{"id": "run-1", "prompt": "again"}, {"prompt": "fresh"}]}),
            {"op": "restart"},
            call({"action": "status", "task_id": "done-1", "includeResults": True}),
        ],
    },
    {
        "name": "driver-restart-ledger-unread",
        "about": "A ledger that is not the driver's own private file is not read, and the batch says so.",
        "source": ["grok_batch.py:477-481", "grok_batch.py:678-708", "test_grok_batch.py:423-458"],
        "steps": [
            call({"action": "submit", "tasks": [{"id": "u-1", "prompt": "p"}]}),
            {"op": "spoil_ledger", "how": "mode-0644"},
            {"op": "restart"},
            call({"action": "status"}),
            {"op": "health"},
        ],
    },
    {
        "name": "driver-restart-ledger-not-json",
        "about": "A ledger that is not JSON is not read, and the batch says so.",
        "source": ["grok_batch.py:704-707"],
        "steps": [
            call({"action": "submit", "tasks": [{"id": "n-1", "prompt": "p"}]}),
            {"op": "spoil_ledger", "how": "not-json"},
            {"op": "restart"},
            call({"action": "status"}),
        ],
    },
]


def end_reasons():
    rows = []
    for outcome in ("ok", "error", "stopped"):
        for abandoned in (False, True):
            kind, reason = grok_batch.turn_end(outcome, abandoned)
            rows.append({"at": "turn_end", "outcome": outcome, "abandoned": abandoned, "kind": kind, "reason": reason})
    for why, person, abandoned in (("its account was signed out", False, False), ("idle grace", True, False),
                                   ("idle grace", False, True)):
        kind, reason = grok_batch.host_end(why, person=person, abandoned=abandoned)
        rows.append({"at": "host_end", "why": why, "person": person, "abandoned": abandoned, "kind": kind,
                     "reason": reason})
    return rows


def session_new():
    socket = "/tmp/nexus-fixture-project.sock"
    wall = "/opt/nexus-fixture/bin/nexus-sandbox"
    cwd = "/tmp/nexus-fixture-home/room"
    return {
        "source": ["account_runtime.py:88-94", "account_runtime.py:97-104", "grok_batch.py:858-861",
                   "backends.py:2074-2075", "test_acp_session_params.py"],
        "cases": [
            {"name": "macos-nc", "mcp": account_runtime.mcp_spec(socket),
             "params": account_runtime.acp_session_params(cwd, account_runtime.mcp_spec(socket))},
            {"name": "linux-wall-dial", "mcp": account_runtime.mcp_spec(socket, wall),
             "params": account_runtime.acp_session_params(cwd, account_runtime.mcp_spec(socket, wall))},
            {"name": "no-project-tools", "mcp": None, "params": account_runtime.acp_session_params(cwd, None)},
        ],
        "refused_shape_2026_12_14": {"cwd": cwd, "mcpServers": [account_runtime.mcp_spec(socket)]},
        "stdio_mcp_server_keys": ["args", "command", "env", "name"],
        "grok_refusal": {"code": -32602, "message_contains": "Invalid params",
                         "data_contains": "data did not match any variant of untagged enum McpServer"},
    }



def v1_header():
    """Commit and release of the checkout this script was pointed at."""
    import subprocess
    root = RPC.parent.parent
    def git(*args):
        return subprocess.check_output(["git", "-C", str(root), *args], text=True).strip()
    commit = git("rev-parse", "HEAD")
    release = git("describe", "--tags", "--exact-match")
    if release.startswith("v"):
        release = release[1:]
    return {"commit": commit, "release": release, "prs": [2044, 2046, 2051, 2054]}


async def main():
    out = {
        "format": "nexus-v1-parity-fixture",
        "card": "child-batch",
        "v1": v1_header(),
        "rig": {"conversation": CONVERSATION, "ceiling": CEILING, "clock_start": CLOCK_START, "harness": "grok"},
        "tool": {"name": grok_batch.TOOL_NAME, **{k: v for k, v in grok_batch.tool_spec().items() if k != "name"}},
        "constants": {
            "LOST_RUNNING": grok_batch.LOST_RUNNING, "LOST_QUEUED": grok_batch.LOST_QUEUED,
            "LOST_NEXT": grok_batch.LOST_NEXT, "MAX_BATCH_TASKS": grok_batch.MAX_BATCH_TASKS,
            "MAX_RESULT_CHARS": grok_batch.MAX_RESULT_CHARS, "SUPPORTED_DEPTH": grok_batch.SUPPORTED_DEPTH,
        },
        "end_reasons": end_reasons(),
        "session_new": session_new(),
        "scenarios": [],
    }
    for scenario in SCENARIOS:
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "acct"
            home.mkdir(mode=0o700)
            rig = Rig(home)
            steps = [await rig.step(dict(s)) for s in scenario["steps"]]
            killed(rig.runner)
            await drain()
        out["scenarios"].append({**scenario, "steps": steps})
    OUT.write_text(json.dumps(out, indent=1, ensure_ascii=False) + "\n")


if __name__ == "__main__":
    asyncio.run(main())
