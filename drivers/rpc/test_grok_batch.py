"""Tests for Grok child-session batch dispatch and tracking (roadmap t-fn-grok-child-batches)."""

import asyncio
import contextlib
import io
import json
import os
import sys
import tempfile
import unittest
from types import SimpleNamespace
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))

from nexus_rpc import grok_account, grok_batch, project_tools  # noqa: E402


class FakeClock:
    def __init__(self, start=100.0):
        self.now = start

    def __call__(self):
        return self.now

    def advance(self, seconds):
        self.now += seconds


class GrokBatchStateTests(unittest.TestCase):
    def test_one_direct_child_lifecycle_and_preserved_result(self):
        clock = FakeClock()
        st = grok_batch.GrokBatchState(max_subagents=1024, clock=clock)
        st.set_remote_shell_jobs(3)

        bid, submitted, promoted = st.submit([{"id": "probe-1", "label": "hostname probe", "prompt": "run hostname", "host": "vision"}])
        self.assertEqual(bid, "b1")
        self.assertEqual(len(submitted), 1)
        self.assertEqual([t.id for t in promoted], ["probe-1"])
        self.assertEqual(st.active_count(), 1)
        self.assertEqual(st.active_labels(), ["hostname probe"])

        st.mark_waiting("probe-1", "running project_shell")
        status_waiting = st.format_status()
        self.assertIn("Supported depth: 1", status_waiting)
        self.assertIn("waiting=1", status_waiting)
        self.assertIn("Remote shell jobs: 3", status_waiting)
        self.assertIn("placement=vision", status_waiting)

        clock.advance(2.5)
        st.complete("probe-1", "vision.local")
        self.assertEqual(st.active_count(), 0)
        results = st.format_results()
        self.assertIn("1 finished", results)
        self.assertIn("vision.local", results)
        self.assertIn("Remote shell jobs: 3", results)
        self.assertIn("depth 1", st.health_line())
        self.assertIn("remote shell jobs 3", st.health_line())

    def test_64_task_batch_and_throughput(self):
        clock = FakeClock()
        st = grok_batch.GrokBatchState(max_subagents=1024, clock=clock)
        tasks = [{"id": f"job-{i}", "label": f"card {i}", "prompt": f"solve card {i}"} for i in range(1, 65)]
        bid, submitted, promoted = st.submit(tasks)
        self.assertEqual(bid, "b1")
        self.assertEqual(len(submitted), 64)
        self.assertEqual(len(promoted), 64)
        self.assertEqual(st.active_count(), 64)
        self.assertEqual(st.counts()["working"], 64)

        clock.advance(30.0)
        for i in range(1, 65):
            st.complete(f"job-{i}", f"done-{i}")
        self.assertEqual(st.active_count(), 0)
        self.assertEqual(st.counts()["finished"], 64)
        self.assertAlmostEqual(st.throughput_per_min(), 128.0, places=1)
        status = st.format_status()
        self.assertIn("finished=64", status)
        self.assertIn("Throughput: 64 finished (128.0/min)", status)

    def test_no_count_of_tasks_per_batch(self):
        # Past the 256 tasks a batch once refused: every task is taken, those over the running limit queued; the one
        # limit is the 1024 child agents (owner, 2026-12-20: "There is only one limit, 1024 max child agents.").
        st = grok_batch.GrokBatchState(max_subagents=1024, clock=FakeClock())
        tasks = [{"id": f"t{i}", "prompt": f"work {i}"} for i in range(1, 1501)]
        _, submitted, promoted = st.submit(tasks)
        self.assertEqual(len(submitted), 1500)
        self.assertEqual(len(promoted), 1024)
        self.assertEqual(st.counts()["queued"], 476)

    def test_lower_limit_queues_and_refills_automatically(self):
        clock = FakeClock()
        st = grok_batch.GrokBatchState(max_subagents=1024, clock=clock)
        tasks = [{"id": f"t{i}", "prompt": f"work {i}"} for i in range(1, 13)]
        _, _, promoted = st.submit(tasks, limit=4)
        self.assertEqual([t.id for t in promoted], ["t1", "t2", "t3", "t4"])
        self.assertEqual(st.counts()["working"], 4)
        self.assertEqual(st.counts()["queued"], 8)
        self.assertIn("at concurrency limit (4/4)", st.tasks["t5"].reason)
        self.assertIn("automatic refill", st.tasks["t5"].next_step)

        peak = st.active_count()
        completed = []
        while st.active_tasks():
            peak = max(peak, st.active_count())
            cur = st.active_tasks()[0]
            clock.advance(1.0)
            st.complete(cur.id, f"ok-{cur.id}")
            completed.append(cur.id)
        self.assertEqual(peak, 4)
        self.assertEqual(len(completed), 12)
        self.assertEqual(st.counts()["finished"], 12)
        self.assertEqual(st.counts()["queued"], 0)

    def test_duplicate_and_invalid_tasks_are_refused_with_reasons(self):
        st = grok_batch.GrokBatchState(max_subagents=16)
        _, submitted, promoted = st.submit([
            {"id": "dup-1", "prompt": "first"},
            {"id": "dup-1", "prompt": "second duplicate"},
            {"id": "empty-1", "prompt": "   "},
        ])
        self.assertEqual([t.id for t in promoted], ["dup-1"])
        refused = [t for t in submitted if t.state == "refused"]
        self.assertEqual(len(refused), 2)
        self.assertTrue(any("duplicate task id" in t.reason and t.next_step for t in refused))
        self.assertTrue(any("missing or empty prompt" in t.reason and t.next_step for t in refused))

    def test_cancel_and_stop_preserve_completed_results_and_block_refill(self):
        clock = FakeClock()
        st = grok_batch.GrokBatchState(max_subagents=16, clock=clock)
        st.submit([{"id": f"k{i}", "prompt": f"p{i}"} for i in range(1, 6)], limit=2)
        clock.advance(1.0)
        st.complete("k1", "preserved-k1")
        # Now k2 and k3 are working, k4 and k5 are queued.
        to_kill = st.stop("stopped by user")
        self.assertEqual(set(to_kill), {"k2", "k3"})
        self.assertEqual(st.active_count(), 0)
        self.assertEqual(st.counts()["finished"], 1)
        self.assertEqual(st.counts()["cancelled"], 4)
        self.assertEqual(st.counts()["queued"], 0)
        self.assertEqual(st.tasks["k1"].result, "preserved-k1")
        self.assertEqual(st.refill(), [])


class GrokBatchRunnerTests(unittest.IsolatedAsyncioTestCase):
    async def test_a_worker_has_no_deadline_and_an_error_without_text_is_named(self):
        # 2026-12-17: a 900 s default cut 24 of 40 workers off mid-work as "worker failed: " (empty).
        self.assertIsNone(grok_batch.DEFAULT_TASK_TIMEOUT_SECONDS)

        async def silent(task):
            raise TimeoutError()

        runner = grok_batch.GrokBatchRunner(max_subagents=2, executor=silent, sweep=None)
        await runner.handle_tool({"action": "submit", "tasks": [{"id": "a", "prompt": "x"}]})
        for _ in range(5):
            await asyncio.sleep(0)
        task = runner.state.tasks["a"]
        self.assertEqual(task.state, "refused")
        self.assertNotEqual(task.reason.strip(), "worker failed:")
        self.assertIn("TimeoutError", task.reason)

    async def test_board_guidance_has_no_side_effect_and_only_appears_with_both_bindings(self):
        for batch, bus in ((False, True), (True, False), (False, False)):
            listed = project_tools.listed_tools(child_batch=batch, query_bus=bus)
            self.assertNotIn("nexus_board", [t["name"] for t in listed])
        from nexus_rpc import backends
        from test_harness_tools import grok_use_tool
        methods = backends.served_methods(SimpleNamespace(harness="grok", bus_status=True))
        self.assertIn("nexus_board", methods)
        request = grok_use_tool("root", "nexus_project__nexus_board")
        self.assertEqual(project_tools.permission(request, "root", methods)["optionId"], "allow-once")
        unknown = grok_use_tool("root", "nexus_project__unknown")
        self.assertEqual(project_tools.permission(unknown, "root", methods)["optionId"], "reject-once")
        query, submit = mock.AsyncMock(), mock.AsyncMock()
        with tempfile.TemporaryDirectory() as tmp:
            async with project_tools.project_tools(Path(tmp), None, [], query_bus=query, child_batch=submit) as (_, socket):
                reader, writer = await asyncio.open_unix_connection(str(socket))
                try:
                    async def call(method, params):
                        writer.write(json.dumps({"jsonrpc": "2.0", "id": 1, "method": method,
                                                "params": params}).encode() + b"\n")
                        await writer.drain()
                        return json.loads(await asyncio.wait_for(reader.readline(), 3))["result"]

                    tools = (await call("tools/list", {}))["tools"]
                    self.assertIn("nexus_board", [t["name"] for t in tools])
                    reply = await call("tools/call", {"name": "nexus_board", "arguments": {
                        "action": "post", "body": "do not forward"}})
                    self.assertTrue(reply["isError"])
                    self.assertIn("nexus_project__nexus_bus_status", reply["content"][0]["text"])
                    self.assertNotIn("do not forward", str(reply))
                    query.assert_not_awaited()
                    submit.assert_not_awaited()
                finally:
                    writer.close()
                    await writer.wait_closed()

    async def test_64_executors_run_together_and_refill_in_order(self):
        entered, release = asyncio.Queue(), asyncio.Event()
        async def execute(task):
            entered.put_nowait(task.id)
            await release.wait()
            return task.id
        runner = grok_batch.GrokBatchRunner(max_subagents=64, executor=execute, sweep=None)
        self.addAsyncCleanup(runner.stop)
        ids = [f"worker-{i}" for i in range(128)]
        await runner.handle_tool({"action": "submit", "limit": 64,
                                  "tasks": [{"id": key, "prompt": "fake work"} for key in ids]})
        self.assertEqual([await asyncio.wait_for(entered.get(), 3) for _ in range(64)], ids[:64])
        self.assertEqual(runner.state.active_count(), 64)
        self.assertEqual(runner.state.counts()["queued"], 64)
        release.set()
        await runner.handle_tool({"action": "wait", "all": True, "timeoutSeconds": 5})
        self.assertEqual([entered.get_nowait() for _ in range(64)], ids[64:])
        self.assertTrue(entered.empty())
        self.assertEqual(runner.state.counts()["finished"], 128)

    async def test_runner_64_tasks_with_limit_refill_wait_and_change_notifications(self):
        changes = []
        peak = 0
        active = 0

        async def fake_exec(task):
            nonlocal active, peak
            active += 1
            peak = max(peak, active)
            await asyncio.sleep(0.005)
            active -= 1
            return f"result-{task.id}"

        runner = grok_batch.GrokBatchRunner(
            max_subagents=1024,
            executor=fake_exec,
            on_change=lambda: changes.append(runner.state.active_count()),
        )
        tasks = [{"id": f"w{i}", "label": f"worker {i}", "prompt": f"do {i}"} for i in range(1, 65)]
        res = await runner.handle_tool({"action": "submit", "tasks": tasks, "limit": 8})
        self.assertFalse(res["isError"])
        self.assertIn("64 accepted, 0 refused", res["content"][0]["text"])

        waited = await runner.handle_tool({"action": "wait", "all": True, "timeoutSeconds": 10})
        self.assertFalse(waited["isError"])
        self.assertIn("finished=64", waited["content"][0]["text"])
        self.assertLessEqual(peak, 8)
        self.assertGreaterEqual(peak, 2)
        self.assertEqual(runner.state.active_count(), 0)
        self.assertTrue(changes)
        self.assertEqual(changes[-1], 0)

        results = await runner.handle_tool({"action": "results"})
        self.assertIn("64 finished", results["content"][0]["text"])
        self.assertIn("result-w64", results["content"][0]["text"])

    async def test_native_children_release_slots_to_the_batch(self):
        from collections import deque
        from nexus_rpc import backends, driver

        started = []
        gates = {key: asyncio.Event() for key in ("a", "b", "c")}

        async def execute(task):
            started.append(task.id)
            await gates[task.id].wait()
            return task.id

        runner = grok_batch.GrokBatchRunner(max_subagents=2, executor=execute, sweep=None)
        self.addAsyncCleanup(runner.stop)
        turn = driver.Turn(SimpleNamespace(harness="grok", grok_batch=runner, max_subagents=2), "", 1)
        turn.sid = "root"
        turn.agents = backends.GrokAgents(turn.sid)
        turn.grok_batch()

        def notice(kind, child):
            return ("_x.ai/session_notification", {"sessionId": turn.sid, "update": {
                "sessionUpdate": kind, "subagent_id": child, "description": child,
            }})

        def deliver(kind, child):
            turn.child_agents(turn.agents.update(*notice(kind, child)))

        class IdleRpc:
            events = deque([
                notice("subagent_finished", "native-1"),
                ("_x.ai/queue/changed", {"sessionId": turn.sid, "runningPromptId": "next"}),
            ])

            async def event(self):
                return self.events.popleft()

        with mock.patch.object(driver, "emit") as emit:
            deliver("subagent_spawned", "native-1")
            deliver("subagent_spawned", "native-2")
            await runner.handle_tool({"action": "submit", "limit": 1, "tasks": [
                {"id": key, "label": key, "prompt": "fake work"} for key in gates
            ]})
            self.assertEqual(runner.state.counts()["queued"], 3)
            self.assertEqual(started, [])

            emit.reset_mock()
            self.assertIn("native-1", await backends.grok_idle(IdleRpc(), turn))
            await asyncio.sleep(0)
            self.assertEqual(started, ["a"])
            self.assertEqual(runner.state.counts()["queued"], 2)
            # The native child came with no worker type in this test (no effort known); the batch's runs at medium.
            emit.assert_called_once_with("child-agents", count=2, labels=["native-2", "a"], efforts=["", "medium"])

            deliver("subagent_finished", "native-1")  # duplicate
            deliver("subagent_finished", "native-2")  # batch limit still holds
            await asyncio.sleep(0)
            self.assertEqual(started, ["a"])

            gates["a"].set()
            await runner.handle_tool({"action": "wait", "task_id": "a", "timeoutSeconds": 1})
            await asyncio.sleep(0)
            self.assertEqual(started, ["a", "b"])
            self.assertEqual(runner.state.tasks["a"].result, "a")

            await runner.stop()
            deliver("subagent_spawned", "native-3")
            deliver("subagent_finished", "native-3")
            await asyncio.sleep(0)
            self.assertEqual(started, ["a", "b"])
            self.assertEqual(runner.state.tasks["c"].state, "cancelled")

    async def test_runner_cancel_and_reconcile_clear(self):
        gate = asyncio.Event()

        async def blocking_exec(task):
            if task.id == "fast":
                return "fast-done"
            await gate.wait()
            return "never"

        runner = grok_batch.GrokBatchRunner(max_subagents=16, executor=blocking_exec)
        await runner.handle_tool({
            "action": "submit",
            "tasks": [
                {"id": "fast", "prompt": "quick"},
                {"id": "slow-1", "prompt": "wait 1"},
                {"id": "slow-2", "prompt": "wait 2"},
            ],
            "limit": 2,
        })
        await runner.handle_tool({"action": "wait", "task_id": "fast", "timeoutSeconds": 5})
        self.assertEqual(runner.state.tasks["fast"].state, "finished")

        await runner.reconcile_clear()
        self.assertEqual(runner.state.active_count(), 0)
        self.assertEqual(runner.state.tasks["fast"].result, "fast-done")
        self.assertEqual(runner.state.tasks["slow-1"].state, "cancelled")
        self.assertEqual(runner.state.tasks["slow-2"].state, "cancelled")
        self.assertEqual(runner.state.tasks["slow-1"].reason, "conversation cleared")

    def test_worker_command_and_listed_tools(self):
        tools_without = [t["name"] for t in project_tools.listed_tools(health=True, shell=True)]
        tools_with = [t["name"] for t in project_tools.listed_tools(health=True, shell=True, child_batch=True)]
        self.assertNotIn("nexus_child_batch", tools_without)
        self.assertIn("nexus_child_batch", tools_with)

        with tempfile.TemporaryDirectory() as td:
            home = Path(td) / "acct"
            home.mkdir()
            fake_bin = Path(td) / "grok"
            fake_bin.write_text("#!/bin/sh\n")
            fake_bin.chmod(0o755)
            with mock.patch.object(grok_account, "LINUX", False), \
                 mock.patch.object(grok_account.sys, "platform", "darwin"), \
                 mock.patch.object(Path, "is_file", return_value=True):
                cmd = grok_account.worker_command(str(fake_bin), home, td, project_socket=str(home / "mcp.sock"))
            self.assertIn("--agent-profile", cmd)
            profile = cmd[cmd.index("--agent-profile") + 1]
            self.assertTrue(profile.endswith("/.grok/agents/nexus-worker.md"))

    async def test_grok_idle_never_emits_text_between_turns(self):
        """Regression for Johnny 2026-12-14 (turn 1578): a late agent_message_chunk during grok_idle must not emit
        text/text-end with no turn open, while subagent_finished and queue/changed still wake cleanly."""
        from collections import deque
        from nexus_rpc import backends

        class FakeRpc:
            def __init__(self, seq):
                self.events = deque(seq)

            async def event(self):
                return self.events.popleft()

        class FakeTurn:
            harness = "grok"
            sid = "s-root"
            adopt = None

            def __init__(self):
                self.agents = backends.GrokAgents(self.sid)
                self.counts = []
                self.deltas = []
                self.ended = 0

            def child_agents(self, count=None):
                self.counts.append(count)

            def delta(self, chunk):
                self.deltas.append(chunk)

            def end(self):
                self.ended += 1

            def goal(self, state, text=""):
                pass

        rpc = FakeRpc([
            ("_x.ai/session_notification", {"sessionId": "s-root", "update": {
                "sessionUpdate": "subagent_spawned", "subagent_id": "c1", "description": "worker 1",
            }}),
            ("session/update", {"sessionId": "s-root", "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": "stray chunk"},
            }}),
            ("_x.ai/session_notification", {"sessionId": "s-root", "update": {
                "sessionUpdate": "subagent_finished", "subagent_id": "c1", "output": "done c1",
            }}),
            ("_x.ai/queue/changed", {"sessionId": "s-root", "runningPromptId": "p-next"}),
        ])
        turn = FakeTurn()
        wake_text = await backends.grok_idle(rpc, turn)
        self.assertEqual(turn.deltas, [])
        self.assertEqual(turn.ended, 0)
        self.assertEqual(turn.adopt, "p-next")
        self.assertIn("done c1", wake_text)
        self.assertEqual(turn.counts[-1], 0)


class Never:
    """An executor whose children never finish, but the ones named to: the driver's own children are processes it
    cannot finish at will, so a restart always finds some running."""

    def __init__(self, finishes=()):
        self.finishes = set(finishes)
        self.gate = asyncio.Event()

    async def __call__(self, task):
        if task.id in self.finishes:
            return f"done {task.id}"
        await self.gate.wait()
        return "never"


def killed(runner):
    """The driver process dying (SIGKILL): no code of its runs again, so nothing more is written."""
    runner._save = lambda: None
    for job in list(runner._jobs.values()):
        job.cancel()


class GrokBatchCancelRefillTests(unittest.IsolatedAsyncioTestCase):
    async def test_a_cancel_starts_the_child_its_refill_promoted(self):
        """Found by the trace check (models/GrokChildBatch.tla): cancelling a running child refilled the queue in the
        state, but the runner never started the promoted task's child, which then showed working forever."""
        started = []

        async def execute(task):
            started.append(task.id)
            await asyncio.Event().wait()

        runner = grok_batch.GrokBatchRunner(max_subagents=4, executor=execute, sweep=None)
        await runner.handle_tool({"action": "submit", "limit": 1, "tasks": [
            {"id": "first", "prompt": "a"}, {"id": "second", "prompt": "b"}]})
        await asyncio.sleep(0)
        self.assertEqual(started, ["first"])
        await runner.handle_tool({"action": "cancel", "task_id": "first"})
        await asyncio.sleep(0)
        self.assertEqual(runner.state.tasks["second"].state, "working")
        self.assertEqual(started, ["first", "second"])
        self.assertIn("second", runner._jobs)
        killed(runner)


class GrokBatchLedgerTests(unittest.IsolatedAsyncioTestCase):
    """The batch ledger across a driver restart (2026-12-14: the driver was restarted after a crash, and the AI's next
    status said "Tasks: none" for work it had submitted)."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.home = Path(self.dir.name) / "acct"
        self.home.mkdir(mode=0o700)

    def tearDown(self):
        self.dir.cleanup()

    def ledger(self):
        return self.home / grok_batch.LEDGER_DIR / "sess-1.json"

    async def first_driver(self):
        first = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never({"done-1"}), sweep=None)
        first.attach_ledger(self.home, "sess-1")
        await first.handle_tool({"action": "submit", "limit": 3, "tasks": [
            {"id": "done-1", "prompt": "quick"},
            {"id": "run-1", "prompt": "long 1"},
            {"id": "run-2", "prompt": "long 2"},
            {"id": "queued-1", "prompt": "later"},
            {"id": "empty-1", "prompt": " "},
        ]})
        await first.handle_tool({"action": "wait", "task_id": "done-1", "timeoutSeconds": 5})
        first.state.mark_waiting("run-2", "running project_shell")
        first._notify()
        self.assertEqual(first.state.tasks["done-1"].state, "finished")
        self.assertEqual(first.state.tasks["queued-1"].state, "working")   # done-1's slot refilled
        await first.handle_tool({"action": "submit", "tasks": [{"id": "queued-2", "prompt": "after"}]})
        self.assertEqual(first.state.tasks["queued-2"].state, "queued")
        killed(first)
        await asyncio.sleep(0)
        return first

    async def test_each_completion_and_its_refill_share_one_durable_snapshot(self):
        gates = [asyncio.Event() for _ in range(3)]

        async def execute(task):
            index = int(task.id)
            await gates[index].wait()
            if index == 1:
                raise RuntimeError("synthetic failure")
            return "done"

        snapshots = []

        def changed():
            record = grok_batch.load_ledger(self.home, "sess-1")
            snapshots.append(tuple(task["state"] for task in record["tasks"]))

        runner = grok_batch.GrokBatchRunner(
            max_subagents=1, executor=execute, on_change=changed, sweep=None,
        )
        runner.attach_ledger(self.home, "sess-1")
        await runner.handle_tool({"action": "submit", "tasks": [
            {"id": str(index), "prompt": "synthetic"} for index in range(3)
        ]})
        self.assertEqual(snapshots, [(), ("working", "queued", "queued")])

        for index, expected in enumerate([
            ("finished", "working", "queued"),
            ("finished", "refused", "working"),
            ("finished", "refused", "finished"),
        ]):
            gates[index].set()
            await runner.handle_tool({"action": "wait", "task_id": str(index), "timeoutSeconds": 1})
            self.assertEqual(snapshots[-1], expected)
        self.assertEqual(len(snapshots), 5)


    async def test_restart_round_trip_reports_lost_and_keeps_results(self):
        await self.first_driver()
        info = os.stat(self.ledger())
        self.assertEqual(info.st_mode & 0o777, 0o600)
        self.assertEqual(os.stat(self.ledger().parent).st_mode & 0o777, 0o700)

        swept = []
        second = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=swept.append)
        second.attach_ledger(self.home, "sess-1")
        await second.swept
        self.assertEqual(swept, [self.home])     # the old driver's children are looked for, and ended
        st = second.state
        self.assertEqual(st.tasks["done-1"].state, "finished")
        self.assertEqual(st.tasks["done-1"].result, "done done-1")
        self.assertEqual(st.tasks["empty-1"].state, "refused")
        self.assertEqual(st.tasks["empty-1"].reason, "missing or empty prompt")
        for tid in ("run-1", "run-2", "queued-1"):
            self.assertEqual(st.tasks[tid].state, "cancelled", tid)
            self.assertEqual(st.tasks[tid].reason, grok_batch.LOST_RUNNING, tid)
            self.assertEqual(st.tasks[tid].next_step, grok_batch.LOST_NEXT, tid)
        self.assertEqual(st.tasks["queued-2"].reason, grok_batch.LOST_QUEUED)
        self.assertEqual(st.active_count(), 0)

        status = (await second.handle_tool({"action": "status"}))["content"][0]["text"]
        self.assertNotIn("Tasks: none", status)
        self.assertIn("6 tasks restored from the saved ledger; 4 of them were queued or running and are lost", status)
        self.assertIn(f"- run-1 [cancelled] batch=b1", status)
        self.assertIn(f"reason={grok_batch.LOST_RUNNING}", status)
        results = (await second.handle_tool({"action": "results"}))["content"][0]["text"]
        self.assertIn("1 finished, 0 still active/queued, 5 refused/cancelled", results)
        self.assertIn("done done-1", results)
        self.assertIn("Driver restart:", results)
        waited = (await second.handle_tool({"action": "wait", "all": True, "timeoutSeconds": 1}))["content"][0]["text"]
        self.assertIn("cancelled=4", waited)
        self.assertIn("restored after a driver restart (4 lost)", st.health_line())

        # Ids and the batch sequence go on: no id is given twice after the restart.
        again = (await second.handle_tool({"action": "submit", "tasks": [
            {"id": "run-1", "prompt": "again"}, {"prompt": "fresh"}]}))["content"][0]["text"]
        self.assertIn("Submitted batch b3", again)
        self.assertIn("duplicate task id 'run-1' already exists (state=cancelled)", again)
        self.assertIn("b3-t2", st.tasks)
        killed(second)

    async def test_restored_state_is_saved_again_and_a_second_restart_keeps_it(self):
        await self.first_driver()
        second = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=lambda home: 0)
        second.attach_ledger(self.home, "sess-1")
        await second.swept
        third = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=None)
        third.attach_ledger(self.home, "sess-1")
        self.assertEqual(third.state.tasks["run-1"].reason, grok_batch.LOST_RUNNING)
        self.assertEqual(third.state.tasks["done-1"].result, "done done-1")
        self.assertIsNone(third.swept)     # nothing ran any more: nothing to look for

    async def test_other_conversation_starts_empty_and_same_conversation_is_a_no_op(self):
        await self.first_driver()
        other = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=None)
        other.attach_ledger(self.home, "sess-2")
        self.assertEqual(other.state.order, [])
        self.assertIn("Tasks: none", other.state.format_status())
        self.assertNotIn("Driver restart", other.state.format_status())

    async def test_unread_ledgers_are_said_never_a_crash(self):
        await self.first_driver()
        good = self.ledger().read_bytes()
        cases = {
            "mode": lambda: os.chmod(self.ledger(), 0o644),
            "link": lambda: (self.ledger().rename(self.ledger().with_name("elsewhere")),
                             os.symlink("elsewhere", self.ledger())),
            "foreign": lambda: self.ledger().write_text(json.dumps({"format": "something else"})),
            "other-conversation": lambda: self.ledger().write_bytes(good.replace(b'"sess-1"', b'"sess-9"')),
            "not-json": lambda: self.ledger().write_bytes(b"\x00garbage"),
            "bad-task": lambda: self.ledger().write_bytes(good.replace(b'"state":"finished"', b'"state":"gone"')),
        }
        expected = {
            "mode": "its mode is 0644, not the driver's private 0600",
            "link": "not a file of the driver's own (a link)",
            "foreign": "not a batch ledger the driver wrote",
            "other-conversation": "a ledger of another conversation",
            "not-json": "not a batch ledger the driver wrote (not JSON)",
            "bad-task": "a malformed ledger (a task)",
        }
        for name, spoil in cases.items():
            with self.subTest(name):
                for leftover in (self.ledger(), self.ledger().with_name("elsewhere")):
                    if leftover.is_symlink() or leftover.exists():
                        leftover.unlink()
                fd = os.open(self.ledger(), os.O_CREAT | os.O_WRONLY, 0o600)
                os.write(fd, good)
                os.close(fd)
                spoil()
                runner = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=None)
                with contextlib.redirect_stderr(io.StringIO()):
                    runner.attach_ledger(self.home, "sess-1")
                status = runner.state.format_status()
                self.assertIn(f"the saved batch ledger was not read ({expected[name]})", status)
                self.assertIn("saved ledger not read", runner.state.health_line())
                self.assertEqual(runner.state.order, [])

    async def test_a_ledger_directory_not_private_is_not_read(self):
        await self.first_driver()
        os.chmod(self.ledger().parent, 0o755)
        runner = grok_batch.GrokBatchRunner(max_subagents=16, executor=Never(), sweep=None)
        with contextlib.redirect_stderr(io.StringIO()):
            runner.attach_ledger(self.home, "sess-1")
        self.assertIn("is not the driver's own private directory", runner.state.format_status())
        # and a save there is refused too, and said
        with contextlib.redirect_stderr(io.StringIO()):
            await runner.handle_tool({"action": "submit", "tasks": [{"id": "x", "prompt": "p"}]})
        self.assertIn("Ledger: not saved", runner.state.format_status())
        self.assertIn("ledger not saved", runner.state.health_line())
        killed(runner)

    def test_orphaned_workers_are_only_the_ones_no_driver_holds(self):
        marker = "/h/acct/.grok/agents/nexus-worker.md"
        worker = f"/usr/bin/sandbox-exec -D X=1 grok agent --no-leader --agent-profile {marker} stdio"
        rows = [
            (100, 1, 100, "/usr/bin/python3 -I -m nexus_rpc.driver grok --binary /g"),     # a live driver
            (200, 100, 200, worker),        # held by it
            (300, 1, 300, worker),          # left by a dead one, now init's
            (400, 77, 400, worker),         # a subreaper's
            (77, 1, 77, "systemd --user"),
            (500, 300, 300, worker),        # not its group's leader
            (600, 1, 600, worker.replace("/h/acct/", "/h/other/")),     # another account's
        ]
        self.assertEqual(grok_batch.orphaned_workers(rows, marker), [300, 400])


class GrokBatchEndReasonTests(unittest.IsolatedAsyncioTestCase):
    """A child the driver cancels because its host ended is told the real cause (2026-12-14: an error-ended turn
    cancelled them as "conversation cleared")."""

    def test_reasons(self):
        self.assertEqual(grok_batch.turn_end("error", False), ("clear", grok_batch.TURN_FAILED))
        self.assertEqual(grok_batch.turn_end("ok", False), ("clear", grok_batch.HOST_ENDED))
        self.assertEqual(grok_batch.turn_end("stopped", False), ("stop", "stopped by user"))
        self.assertEqual(grok_batch.turn_end("error", True), ("stop", "driver stopped"))
        self.assertEqual(grok_batch.host_end("x", person=True, abandoned=False), ("stop", "stopped by user"))
        self.assertEqual(grok_batch.host_end("x", person=False, abandoned=True), ("stop", "driver stopped"))
        self.assertEqual(grok_batch.host_end("its account was signed out", person=False, abandoned=False),
                         ("clear", "its Grok host ended: its account was signed out"))

    async def test_a_turn_that_ends_in_an_error_says_so(self):
        from nexus_rpc import driver

        runner = grok_batch.GrokBatchRunner(max_subagents=4, executor=Never(), sweep=None)
        await runner.handle_tool({"action": "submit", "tasks": [{"id": "c1", "prompt": "p"}]})
        reader = asyncio.StreamReader()
        with tempfile.TemporaryDirectory() as home:
            args = SimpleNamespace(harness="grok", account="test", account_home=Path(home), cwd=home, resume=None,
                                   limit=None, project_root=None, keep_out=[], instructions="", grok_batch=runner)
            with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(driver, "enrolled", lambda *a: None), \
                    mock.patch.object(driver, "home_for", lambda *a: Path(home)):
                serving = asyncio.ensure_future(driver.serve(args, reader))
                reader.feed_data(b'{"kind":"send","turn":1,"prompt":"hi"}\n')
                for _ in range(200):
                    if runner.state.tasks["c1"].state != "working":
                        break
                    await asyncio.sleep(0)
                reader.feed_eof()
                await asyncio.wait_for(serving, 5)
        self.assertEqual(runner.state.tasks["c1"].state, "cancelled")
        self.assertEqual(runner.state.tasks["c1"].reason, grok_batch.TURN_FAILED)
        self.assertFalse(runner.state.stopped)

    async def test_a_kept_host_released_ends_its_children_with_why(self):
        from nexus_rpc import driver

        runner = grok_batch.GrokBatchRunner(max_subagents=4, executor=Never(), sweep=None)
        await runner.handle_tool({"action": "submit", "tasks": [{"id": "c1", "prompt": "p"}, {"id": "c2", "prompt": "q"}]})
        args = SimpleNamespace(harness="grok", model="", effort="", cwd=".", bus_status=False, native_bus=False,
                               bus_sender=None, grok_batch=runner)
        turn = driver.Turn(args, "one", 1)
        closed = []

        class Resources:
            async def aclose(self):
                closed.append([runner.state.tasks[t].state for t in ("c1", "c2")])

        async def reap(proc, rpc, **kw):
            pass

        turn.host, turn.resources = (SimpleNamespace(pid=1), SimpleNamespace()), Resources()
        with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(driver, "reap", reap):
            await turn.release(why=driver.ENDED_SIGNED_OUT)
        self.assertEqual(closed, [["cancelled", "cancelled"]])     # ended before the socket closes
        self.assertEqual(runner.state.tasks["c1"].reason, "its Grok host ended: its account was signed out")

        runner2 = grok_batch.GrokBatchRunner(max_subagents=4, executor=Never(), sweep=None)
        await runner2.handle_tool({"action": "submit", "tasks": [{"id": "c1", "prompt": "p"}]})
        args.grok_batch = runner2
        turn.host, turn.resources = (SimpleNamespace(pid=1), SimpleNamespace()), None
        with contextlib.redirect_stdout(io.StringIO()), mock.patch.object(driver, "reap", reap):
            await turn.release()
        self.assertEqual(runner2.state.tasks["c1"].reason, "stopped by user")
        self.assertTrue(runner2.state.stopped)


if __name__ == "__main__":
    unittest.main()
