"""Live person nudge preemption in project_tools / broker_tools / driver without session/cancel."""
import asyncio
from pathlib import Path
import tempfile
from types import SimpleNamespace
import time
import unittest

from nexus_rpc import broker_tools, driver, project_tools


class PreemptTools(unittest.IsolatedAsyncioTestCase):
    async def test_person_steer_preempts_project_shell_and_peer_steer_does_not(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "peer turn", 1)
        with tempfile.TemporaryDirectory(prefix="nx-preempt-") as work, tempfile.TemporaryDirectory(prefix="nx-s-") as scratch:
            preempt = turn.preempt_handle()
            # Peer steer (person=False) does NOT preempt in-flight wait.
            short_task = asyncio.create_task(
                project_tools.shell(None, Path(work), Path(scratch), "sleep 0.15 && echo done",
                                    setup={"path": "/bin:/usr/bin", "reads": [], "env": {}}, preempt=preempt)
            )
            await asyncio.sleep(0.03)
            turn.take_steer(1, "peer note", person=False)
            res_short = await short_task
            self.assertFalse(res_short["isError"])
            self.assertIn("done", res_short["content"][0]["text"])

            # Person steer (person=True) immediately preempts a slow shell without running out the timer.
            started = time.monotonic()
            long_task = asyncio.create_task(
                project_tools.shell(None, Path(work), Path(scratch), "sleep 10",
                                    setup={"path": "/bin:/usr/bin", "reads": [], "env": {}}, preempt=preempt)
            )
            await asyncio.sleep(0.05)
            turn.take_steer(2, "Glenn: stop and check this", person=True)
            turn.preempt_person_steer()
            res_long = await long_task
            elapsed = time.monotonic() - started
            self.assertLess(elapsed, 2.0)
            self.assertFalse(res_long["isError"])
            self.assertEqual(res_long["content"][0]["text"], project_tools.INTERRUPTED_TEXT)

            # While person steer is still queued ahead in QUEUES (not taken yet), another shell call returns at once.
            immediate = await project_tools.shell(None, Path(work), Path(scratch), "sleep 10",
                                                  setup={"path": "/bin:/usr/bin", "reads": [], "env": {}}, preempt=preempt)
            self.assertEqual(immediate["content"][0]["text"], project_tools.INTERRUPTED_TEXT)

            # Once agy takes the person steer in, tools run normally again.
            turn.taken(2)
            resumed = await project_tools.shell(None, Path(work), Path(scratch), "echo back",
                                                setup={"path": "/bin:/usr/bin", "reads": [], "env": {}}, preempt=preempt)
            self.assertIn("back", resumed["content"][0]["text"])

    async def test_person_steer_preempts_broker_ssh_and_keeps_remote_job_in_ledger(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "work", 1)
        preempt = turn.preempt_handle()
        ssh_jobs = {}

        async def slow_runner(argv, cwd, timeout=600):
            await asyncio.sleep(10)
            return 0, b"nexus-job-exit 0123456789abcdef 0 0\n", False

        async def fake_ssh(arguments, home, cwd, registry, tmp=()):
            return ["ssh", "host"], None

        with tempfile.TemporaryDirectory(prefix="nx-home-") as home:
            call_task = asyncio.create_task(
                broker_tools.call("nexus_ssh", {"action": "run", "host": "vision", "command": "make"},
                                  ai="emma", home=home, runner=slow_runner, ssh=fake_ssh,
                                  job=lambda: "0123456789abcdef", ssh_jobs=ssh_jobs, preempt=preempt)
            )
            await asyncio.sleep(0.05)
            turn.take_steer(1, "Glenn: pause", person=True)
            turn.preempt_person_steer()
            res = await call_task
            self.assertFalse(res["isError"])
            txt = res["content"][0]["text"]
            self.assertIn(broker_tools.INTERRUPTED_TEXT, txt)
            self.assertIn("0123456789abcdef", txt)


if __name__ == "__main__":
    unittest.main()
