"""Harness startup failures must reach the tab even if the prompt never answers. In-memory RPC only."""

import unittest
from pathlib import Path
from unittest.mock import Mock, patch

from nexus_rpc import backends, codex_account, driver
from test_tool_link import Harness, SID


class Toolbox(unittest.IsolatedAsyncioTestCase):
    async def test_codex_reports_a_failed_nexus_server_before_the_next_message(self):
        # Shape from fixtures/codex-0.167.2-subagent-early-turn.json. Before thread/start answers, the
        # driver has no goal yet. Afterwards only this thread's own server can fail the turn.
        for opening in (True, False):
            with self.subTest(opening=opening):
                harness = Harness()
                rpc = driver.Rpc(harness.proc, harness="codex")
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
        rpc = driver.Rpc(harness.proc, harness="codex")
        rpc.goal = backends.CodexGoal(SID, Mock())
        for name, thread, status in (("other", SID, "failed"), ("nexus", "child", "failed"),
                                     ("nexus", SID, "starting"), ("nexus", SID, "ready")):
            event = {"method": "mcpServer/startupStatus/updated",
                     "params": {"name": name, "threadId": thread, "status": status}}
            harness.feed(event)
            self.assertEqual(await rpc.read(), event)

    async def test_other_harnesses_pass_the_notification_through(self):
        event = {"method": "mcpServer/startupStatus/updated",
                 "params": {"name": "nexus", "threadId": SID, "status": "failed"}}
        for name in ("grok", "muse", "antigravity"):
            harness = Harness()
            rpc = driver.Rpc(harness.proc, harness=name)
            harness.feed(event)
            self.assertEqual(await rpc.read(), event)

    def test_codex_startup_deadline_is_separate_from_the_tool_deadline(self):
        with patch.object(codex_account, "SUPPORTS_LIMIT", True), patch.object(
                codex_account, "permission_settings", return_value=(Path("/work"), [], {})):
            for admin in (True, False):
                command = codex_account.chat_command("codex", "/home", "/work", project_socket="/sock", admin=admin)
                self.assertIn("mcp_servers.nexus.startup_timeout_sec=15", command)
                self.assertIn(f"mcp_servers.nexus.tool_timeout_sec={codex_account.TOOL_TIMEOUT_SECONDS}", command)

    def check_splits(self, message, expected, *, step_end=False):
        # Include the boundaries inside "tool" and the name itself. No prompt answer is sent.
        for split in range(len(message) + 1):
            with self.subTest(split=split):
                turn = Mock(harness="antigravity", sid=SID, agents=None)
                update = backends.acp_update(turn)
                with self.assertRaisesRegex(backends.Failure, expected):
                    for chunk in (message[:split], message[split:]):
                        update("session/update", {"sessionId": SID, "update": {
                            "sessionUpdate": "agent_message_chunk", "content": {"type": "text", "text": chunk}}})
                    if step_end:
                        update.end_step()
                turn.delta.assert_not_called()

    def test_antigravity_keeps_the_refused_tool_name_at_every_split(self):
        self.check_splits('agent executor error: building toolbox: tool "mcp_nexus_project_nexus_sprint" '
                          'advertises an invalid parameter schema', "refused the nexus tool nexus_sprint")

    def test_antigravity_reports_other_causes_at_line_or_step_end(self):
        message = "agent executor error: building toolbox: tools/list failed"
        self.check_splits(message + "\n", "tools/list failed")
        self.check_splits(message, "tools/list failed", step_end=True)
