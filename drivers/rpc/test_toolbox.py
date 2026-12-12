"""Harness startup failures must reach the tab even if the prompt never answers. In-memory RPC only."""

import unittest
from unittest.mock import Mock

from nexus_rpc import backends, driver
from test_tool_link import Harness, SID


class Toolbox(unittest.IsolatedAsyncioTestCase):
    async def test_codex_reports_a_failed_nexus_server_before_the_next_message(self):
        # Shape from fixtures/codex-0.167.2-subagent-early-turn.json. Before thread/start answers, the
        # driver has no goal yet. Afterwards only this thread's own server can fail the turn.
        for opening in (True, False):
            with self.subTest(opening=opening):
                harness = Harness()
                rpc = driver.Rpc(harness.proc)
                if not opening:
                    rpc.goal = backends.CodexGoal(SID, Mock())
                harness.feed({"method": "mcpServer/startupStatus/updated", "params": {
                    "threadId": SID, "name": "nexus", "status": "failed", "failureReason": None,
                    "error": "handshake failed\nuser@example.com"}})
                with self.assertRaises(backends.Failure) as failure:
                    await rpc.read()
                self.assertEqual(failure.exception.code, "harness")
                self.assertIn("Codex", str(failure.exception))
                self.assertIn("handshake failed", str(failure.exception))
                self.assertNotIn("user@example.com", str(failure.exception))
                self.assertTrue(failure.exception.fix)

    async def test_codex_other_servers_children_and_success_do_not_fail_the_turn(self):
        harness = Harness()
        rpc = driver.Rpc(harness.proc)
        rpc.goal = backends.CodexGoal(SID, Mock())
        for name, thread, status in (("other", SID, "failed"), ("nexus", "child", "failed"),
                                     ("nexus", SID, "starting"), ("nexus", SID, "ready")):
            event = {"method": "mcpServer/startupStatus/updated",
                     "params": {"name": name, "threadId": thread, "status": status}}
            harness.feed(event)
            self.assertEqual(await rpc.read(), event)

    def test_antigravity_fails_without_a_refused_schema_or_prompt_answer(self):
        turn = Mock(harness="antigravity", sid=SID, agents=None)
        update = backends.acp_update(turn)

        def say(chunk):
            update("session/update", {"sessionId": SID, "update": {
                "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}})

        say("agent executor error: building tool")
        with self.assertRaisesRegex(backends.Failure, "tools/list failed"):
            say("box: tools/list failed")
        turn.delta.assert_not_called()
