"""Live person nudge preemption in project_tools / broker_tools / driver without session/cancel."""
import asyncio
import json
from pathlib import Path
import tempfile
from types import SimpleNamespace
import time
import unittest
from unittest import mock

from nexus_rpc import backends, broker_tools, driver, project_tools


class PreemptTools(unittest.IsolatedAsyncioTestCase):
    async def test_correction_waits_for_older_message_on_every_rpc_harness(self):
        for harness in ("muse", "codex", "grok", "antigravity"):
            for accepted in (False, True):
                with self.subTest(harness=harness, accepted=accepted), mock.patch.object(driver, "emit"):
                    turn = driver.Turn(SimpleNamespace(harness=harness, cwd="/tmp"), "first", 1)
                    rpc = SimpleNamespace(write=mock.AsyncMock())
                    turn.take_steer(1, "medium", person=True)
                    turn.take_steer(2, "correction: high", person=True)
                    await turn.steering(rpc, "input", lambda text: {"text": text})
                    await turn.push_steers()
                    self.assertEqual(rpc.write.await_count, 1)
                    turn.steer_answer(1, accepted)
                    await turn.push_steers()
                    expected = ["medium", "correction: high"] if accepted else ["medium"]
                    self.assertEqual([args.args[0]["params"]["text"] for args in rpc.write.await_args_list], expected)
                    if not accepted:
                        self.assertEqual([i for i, _ in turn.steers], [1, 2])
                        self.assertFalse(turn.preempt_handle().pending())

    async def test_muse_correction_targets_the_persons_turn_after_an_adopted_turn(self):
        turn = driver.Turn(SimpleNamespace(harness="muse", cwd="/tmp", model="", effort=""), "medium", 1)
        turn.sid, turn.adopt = "session", "background"
        turn.agents = backends.MuseAgents()
        calls = []

        class Rpc:
            saw_background = False

            async def event(self):
                if not self.saw_background:
                    self.saw_background = True
                    return "item/completed", {"sessionId": turn.sid, "item": {
                        "turnId": "background", "kind": "agentMessage", "text": "Background result"}}
                tid = "person" if any(kind == "turn/start" for kind, _ in calls) else "background"
                return "turn/completed", {"sessionId": turn.sid, "turnId": tid, "terminal": "completed"}

            async def call(self, method, params, **kwargs):
                calls.append((method, params["input"][0]["text"]))
                return {"turnId": "person"}

            async def write(self, request):
                params = request["params"]
                calls.append((params["expectedTurnId"], params["input"][0]["text"]))
                turn.steer_answer(1, True)

        with mock.patch.object(driver, "emit") as emitted:
            turn.take_steer(1, "correction: high", person=True)
            await asyncio.wait_for(backends.muse_prompt(Rpc(), turn), 2)
        emitted.assert_any_call("text", turn=1, delta="Background result")
        self.assertEqual(calls, [("turn/start", "medium"), ("person", "correction: high")])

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

    async def test_refused_person_steer_clears_preempt_and_queues_steers_serialize(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "work", 1)
        preempt = turn.preempt_handle()
        written = []
        inbox = asyncio.Queue()

        class FakeRpc:
            steered = None
            push_steers = None
            events = []

            async def write(self, msg):
                written.append(msg)

            async def read(self, answered=None):
                msg = await inbox.get()
                ident = int(msg["id"][len(driver.STEER):])
                self.steered(ident, "error" not in msg)
                if self.push_steers is not None:
                    await self.push_steers()
                if answered and answered():
                    return {}
                return msg

        rpc = FakeRpc()
        with mock.patch.object(driver, "emit"):
            if True:
                turn.take_steer(1, "Hi Emma", person=True)
                turn.take_steer(2, "It still says you are out of credits", person=True)
                turn.take_steer(3, "Follow-up", person=False)
                await turn.steering(rpc, "session/prompt", lambda s: {"prompt": s})
                # Only S1 is written while the turn's initial prompt is still ahead.
                self.assertEqual([m["id"] for m in written], ["nexus-steer-1"])
                self.assertTrue(preempt.pending())

                # If S1 is refused while S2/S3 are gone (or alone), refused person steer never poisons preempt:
                turn_refused = driver.Turn(args, "work", 2)
                preempt_refused = turn_refused.preempt_handle()
                turn_refused.take_steer(10, "Hi Emma", person=True)
                turn_refused.flight.add(10)
                self.assertTrue(preempt_refused.pending())
                turn_refused.steer_answer(10, False)
                self.assertIn(10, turn_refused.refused)
                self.assertFalse(preempt_refused.pending())
                with tempfile.TemporaryDirectory(prefix="nx-preempt-") as work, \
                        tempfile.TemporaryDirectory(prefix="nx-s-") as scratch:
                    res = await project_tools.shell(
                        None, Path(work), Path(scratch), "echo clean",
                        setup={"path": "/bin:/usr/bin", "reads": [], "env": {}}, preempt=preempt_refused,
                    )
                    self.assertFalse(res["isError"])
                    self.assertIn("clean", res["content"][0]["text"])

                # Now complete the initial prompt -> S1 becomes running and S2 is pushed next (S3 still waits).
                await inbox.put({"id": "nexus-steer-1", "result": {"stopReason": "end_turn"}})
                await inbox.put({"id": "nexus-steer-2", "result": {"stopReason": "end_turn"}})
                await inbox.put({"id": "nexus-steer-3", "result": {"stopReason": "end_turn"}})
                await turn.steered_end(rpc)
                self.assertEqual([m["id"] for m in written], ["nexus-steer-1", "nexus-steer-2", "nexus-steer-3"])
                self.assertFalse(preempt.pending())

    async def test_parent_tool_holds_queues_steer_and_subagent_mcp_is_isolated(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "work", 1)
        preempt = turn.preempt_handle()
        written = []

        class FakeRpc:
            steered = None
            push_steers = None
            events = []

            async def write(self, msg):
                written.append(msg)

        rpc = FakeRpc()
        with mock.patch.object(driver, "emit"):
            await turn.steering(rpc, "session/prompt", lambda s: {"prompt": s})
            turn.ahead = False  # running inside steered_end with an active steered prompt
            turn.flight.add(1)
            turn.sent.append(1)

            # A child sub-agent MCP call ('<subagent>:<call>') neither holds parent steers nor gets preempted.
            turn.note_acp_tool("sub-uuid:call-1", "call_mcp_tool", "in_progress")
            self.assertFalse(turn.parent_tool_active())
            turn.take_steer(2, "Hi Emma", person=True)
            turn.preempt_person_steer()
            self.assertFalse(preempt.pending())
            await turn.push_steers()
            self.assertEqual([m["id"] for m in written], ["nexus-steer-2"])
            turn.steer_answer(1, True)  # S2 becomes the running prompt
            written.clear()

            # Now the parent starts a 40s GitHub / shell query (bare toolCallId without ':').
            turn.note_acp_tool("parent-call-1", "call_mcp_tool", "in_progress")
            self.assertTrue(turn.parent_tool_active())
            turn.take_steer(3, "No. Please continue with nexus v2 work.", person=True)
            turn.preempt_person_steer()
            # Preempt IS armed because a parent tool is active, and S3 is held until the parent tool completes.
            self.assertTrue(preempt.pending())
            await turn.push_steers()
            self.assertEqual(written, [])

            # As soon as the parent tool finishes, S3 flushes automatically without waiting for another user Enter.
            turn.note_acp_tool("parent-call-1", "call_mcp_tool", "completed")
            await asyncio.sleep(0)
            await asyncio.sleep(0)
            self.assertEqual([m["id"] for m in written], ["nexus-steer-3"])
            turn.note_acp_tool("sub-uuid:call-1", "call_mcp_tool", "completed")

    async def test_a_new_turn_on_a_kept_host_never_interrupts_a_sub_agents_tool_call(self):
        # The host kept for sub-agents (Grok, Muse, Codex) runs the next turn in the same Turn (renew). A tool call
        # still waiting then is a child's: neither the new turn nor a person's message in it may answer it with
        # INTERRUPTED_TEXT, or the child ends its work unfinished. No real time: only yields to the loop.
        for harness in ("grok", "muse", "codex"):
            with self.subTest(harness=harness), mock.patch.object(driver, "emit"):
                args = SimpleNamespace(harness=harness, model="", effort="", cwd="/tmp")
                turn = driver.Turn(args, "spawn a child", 1)
                child_wait = turn.preempt_handle().wait_task()   # the child's project_shell / nexus_ssh in flight
                await asyncio.sleep(0)
                turn.renew("friend status line", 2, wake=False)
                await asyncio.sleep(0)
                self.assertFalse(child_wait.done(), "the new turn interrupted the child's tool call")
                turn.take_steer(1, "a person's message into the new turn", person=True)
                turn.preempt_person_steer()
                await asyncio.sleep(0)
                self.assertFalse(child_wait.done(), "a message of the new turn interrupted the child's earlier call")
                child_wait.cancel()
                await asyncio.gather(child_wait, return_exceptions=True)

    async def test_the_harness_cancel_ends_its_abandoned_call_and_a_child_call_runs_on(self):
        # Muse cuts a call at 3 minutes and says so with MCP's notifications/cancelled. A call it abandoned that still
        # waits when the next turn opens (renew wakes nothing since #1165) ends at that cancel, as a preempt ends it;
        # a sub-agent's call on the same connection with no cancel runs on. No real time: only yields to the loop.
        turn = driver.Turn(SimpleNamespace(harness="muse", model="", effort="", cwd="/tmp"), "work", 1)
        handle = project_tools.Cancellable(turn.preempt_handle())
        replies = []

        class Writer:
            def write(self, data):
                replies.append(json.loads(data))

            async def drain(self):
                pass

        async def respond(msg, send):
            wait = handle.wait_task()   # project_shell / nexus_ssh waiting on its command, as shell() does
            await wait
            return {"jsonrpc": "2.0", "id": msg["id"],
                    "result": {"content": [{"type": "text", "text": project_tools.INTERRUPTED_TEXT}]}}

        async def settle():
            for _ in range(20):
                await asyncio.sleep(0)

        def line(obj):
            return json.dumps(obj).encode() + b"\n"

        reader = asyncio.StreamReader()
        with mock.patch.object(driver, "emit"):
            serving = asyncio.create_task(project_tools.answer_each(reader, Writer(), respond))
            reader.feed_data(line({"jsonrpc": "2.0", "id": 7, "method": "tools/call", "params": {"name": "project_shell"}}))
            reader.feed_data(line({"jsonrpc": "2.0", "id": 8, "method": "tools/call", "params": {"name": "project_shell"}}))
            await settle()
            turn.renew("the next turn", 2, wake=False)
            await settle()
            self.assertEqual(replies, [])
            reader.feed_data(line({"jsonrpc": "2.0", "method": "notifications/cancelled",
                                   "params": {"requestId": 7, "reason": "timed out"}}))
            await settle()
            self.assertEqual([r["id"] for r in replies], [7], "the abandoned call did not end at the harness's cancel")
            reader.feed_data(line({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 99}}))
            await settle()
            self.assertEqual([r["id"] for r in replies], [7], "a cancel of another request ended the child's call")
            reader.feed_data(line({"jsonrpc": "2.0", "method": "notifications/cancelled", "params": {"requestId": 8}}))
            reader.feed_eof()
            await serving
        self.assertEqual([r["id"] for r in replies], [7, 8])

    async def test_parent_tool_hold_expires_cleanly_if_update_dropped(self):
        args = SimpleNamespace(harness="antigravity", model="", effort="high", cwd="/tmp")
        turn = driver.Turn(args, "work", 1)
        written = []

        class FakeRpc:
            steered = None
            push_steers = None
            events = []

            async def write(self, msg):
                written.append(msg)

        rpc = FakeRpc()
        with mock.patch.object(driver, "emit"), mock.patch.object(driver, "PARENT_TOOL_HOLD_MAX_SECONDS", 0.03):
            await turn.steering(rpc, "session/prompt", lambda s: {"prompt": s})
            turn.note_acp_tool("dropped-parent-call", "run_command", "in_progress")
            turn.take_steer(1, "Fallback flush check", person=True)
            await turn.push_steers()
            self.assertEqual(written, [])
            await asyncio.sleep(0.06)
            self.assertEqual([m["id"] for m in written], ["nexus-steer-1"])


if __name__ == "__main__":
    unittest.main()
