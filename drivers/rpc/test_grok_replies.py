"""Synthetic ACP result waves crossing a Grok parent turn boundary."""
import asyncio
from collections import deque
from types import SimpleNamespace
import unittest
from unittest import mock

from nexus_rpc import backends, driver


ROOT = "provider-session"


def notice(kind, i, **update):
    return backends.GrokAgents.METHOD, {"sessionId": ROOT, "update": {
        "sessionUpdate": kind, "subagent_id": f"c{i:02}", **update,
    }}


def completed(i, **update):
    return notice("subagent_finished", i, output=f"result-{i:02} " + "ab " * 200, **update)


def queue(prompt):
    return "_x.ai/queue/changed", {"sessionId": ROOT, "runningPromptId": prompt}


class FakeACP:
    def __init__(self, events=(), prompt_events=()):
        self.events = deque(events)
        self.prompt_events = prompt_events
        self.prompts = []

    async def event(self):
        if self.events:
            return self.events.popleft()
        await asyncio.Future()

    async def call(self, method, params, handle, *, written, **_):
        assert method == "session/prompt"
        self.prompts.append(params)
        await written()
        for event in self.prompt_events:
            handle(*event)
        return {"stopReason": "end_turn"}


class GrokResultWakes(unittest.IsolatedAsyncioTestCase):
    def turn(self):
        turn = driver.Turn(SimpleNamespace(harness="grok", model="", effort="", cwd="."), "person prompt", 1)
        turn.sid = ROOT
        turn.agents = backends.GrokAgents(ROOT)
        turn.caps = {}
        turn.model = turn.session_model = ""
        turn.effort = turn.session_effort = ""
        turn.instructions = ""
        return turn

    async def test_64_across_parent_and_result_turns(self):
        turn = self.turn()
        prompt_events = [notice("subagent_spawned", i) for i in range(64)]
        prompt_events += [completed(i, will_wake=True) for i in range(24)]
        prompt_events += [notice("subagent_spawned", 64), completed(64, will_wake=False)]
        first_id = "subagent-completed-first"
        second_id = "subagent-completed-second"
        events = [completed(i, will_wake=True) for i in range(24, 56)]
        events += [completed(0, will_wake=True), queue(first_id)]
        events += [completed(i, will_wake=True) for i in range(56, 64)]
        events += [notice("turn_completed", 0, prompt_id=first_id), completed(40, will_wake=True), queue(second_id)]
        rpc = FakeACP(events, prompt_events)
        with mock.patch.object(driver, "emit"):
            await backends.acp_prompt(rpc, turn)
            self.assertEqual(turn.children, 40)
            first = await backends.grok_idle(rpc, turn)
            self.assertEqual(first, backends.woke([f"c{i:02}: result-{i:02} " + "ab " * 200 for i in range(56)]))
            self.assertEqual(len(first.splitlines()), 17)
            self.assertTrue(all(len(line.removeprefix("- ")) <= 400 for line in first.splitlines()[1:]))
            self.assertEqual(turn.children, 8)
            turn.renew(first, 2, True)
            await backends.acp_prompt(rpc, turn)
            self.assertEqual(len(rpc.prompts), 1)
            self.assertEqual(turn.children, 0)
            second = await backends.grok_idle(rpc, turn)
        self.assertEqual(second, backends.woke([f"c{i:02}: result-{i:02} " + "ab " * 200 for i in range(56, 64)]))

    async def test_cancelled_idle_reader_keeps_summary_for_next_reader(self):
        turn = self.turn()
        rpc = FakeACP([notice("subagent_spawned", 0), completed(0, will_wake=True)])
        with mock.patch.object(driver, "emit"):
            reader = asyncio.create_task(backends.grok_idle(rpc, turn))
            await asyncio.sleep(0)
            self.assertEqual(turn.children, 0)
            reader.cancel()
            with self.assertRaises(asyncio.CancelledError):
                await reader
            rpc.events.append(queue("subagent-completed-0"))
            first = await backends.grok_idle(rpc, turn)
        self.assertIn("c00: result-00", first)

    async def test_result_queue_before_parent_ack_preserves_its_reply(self):
        await self.check_crossing_reply({"will_wake": True})

    async def test_running_result_without_will_wake_keeps_host(self):
        await self.check_crossing_reply({})

    async def check_crossing_reply(self, flags):
        turn = self.turn()
        own = "subagent-completed-c00"
        reply = "wake turn reply"
        rpc = FakeACP(prompt_events=[
            notice("subagent_spawned", 0),
            completed(0, **flags),
            queue(own),
            ("session/update", {"sessionId": ROOT, "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": reply},
            }}),
            notice("turn_completed", 0, prompt_id=own),
        ])
        turn.account_home = None
        turn.host = (SimpleNamespace(returncode=None), rpc)
        turn.resources = SimpleNamespace(aclose=mock.AsyncMock())
        with mock.patch.object(driver, "emit"), mock.patch.object(turn, "delta") as delta, \
                mock.patch.object(driver, "process_env"), mock.patch.object(driver, "reap", new_callable=mock.AsyncMock):
            await turn.run()
            delta.assert_not_called()
            self.assertEqual(turn.children, 0)
            self.assertIsNotNone(turn.host)
            first = await asyncio.wait_for(turn.idle(), 1)
            self.assertEqual(first, backends.woke(["c00: result-00 " + "ab " * 200] if flags else []))
            turn.renew(first, 2, True)
            await asyncio.wait_for(backends.acp_prompt(rpc, turn), 1)
            delta.assert_called_once_with(reply)
        self.assertEqual(len(rpc.prompts), 1)

    async def test_no_pending_work_reaps_host(self):
        for events in ([], [completed(0, will_wake=False)],
                       [("_x.ai/queue/changed", {"sessionId": "other", "runningPromptId": "subagent-completed-1"})],
                       [queue("ordinary-prompt")]):
            with self.subTest(events=events):
                turn = self.turn()
                turn.account_home = None
                turn.host = (SimpleNamespace(returncode=None), FakeACP(prompt_events=events))
                turn.resources = SimpleNamespace(aclose=mock.AsyncMock())
                with mock.patch.object(driver, "emit"), mock.patch.object(driver, "process_env"), \
                        mock.patch.object(driver, "reap", new_callable=mock.AsyncMock) as reap:
                    await turn.run()
                    self.assertIsNone(turn.host)
                    reap.assert_awaited_once()

    async def test_pending_summary_alone_expires_at_idle_grace(self):
        turn = self.turn()
        turn.agents.update(*completed(0, will_wake=True))
        turn.host = (SimpleNamespace(returncode=None), FakeACP())
        with mock.patch.object(driver, "IDLE_GRACE", 0), mock.patch.object(turn, "release") as release:
            self.assertIsNone(await asyncio.wait_for(turn.idle(), 1))
            release.assert_awaited_once_with(why=driver.ENDED_IDLE)

    async def test_crossing_completion_follows_its_own_prompt(self):
        turn = self.turn()
        own = "subagent-completed-1"
        parent = {"sessionId": ROOT, "promptId": "person"}
        wake = {"sessionId": ROOT, "promptId": own}
        method = "_x.ai/session/prompt_complete"
        rpc = FakeACP(prompt_events=[queue(own), (method, wake), (method, parent),
                                     notice("turn_completed", 1, prompt_id=own)])
        with mock.patch.object(driver, "emit"), mock.patch.object(backends, "grok_completion_limit") as limit:
            await backends.acp_prompt(rpc, turn)
            limit.assert_called_once_with(parent)
            summary = await asyncio.wait_for(backends.grok_idle(rpc, turn), 1)
            turn.renew(summary, 2, True)
            await asyncio.wait_for(backends.acp_prompt(rpc, turn), 1)
            self.assertEqual(limit.call_args_list, [mock.call(parent), mock.call(wake)])
            self.assertEqual(len(rpc.prompts), 1)
