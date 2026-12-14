"""Tests for Grok child-session batch dispatch and tracking (roadmap t-fn-grok-child-batches)."""

import asyncio
import sys
import tempfile
import unittest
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


if __name__ == "__main__":
    unittest.main()
