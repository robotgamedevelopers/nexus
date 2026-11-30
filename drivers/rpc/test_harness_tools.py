"""The served tools reach Grok and Muse: approval shapes, the project default, and each harness's launch settings.

Unit tests: no harness binary, no sockets, no network, no real time; files only under a temporary directory.
"""

import asyncio
import json
import os
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from nexus_rpc import grok_account, muse_account
from nexus_rpc.account_runtime import process_env
from nexus_rpc.driver import DECIDE, Rpc, project_enabled
from nexus_rpc.project_tools import COMMAND, muse_choice, permission

OPTIONS = [{"optionId": "always-allow", "kind": "allow_always"}, {"optionId": "allow-once", "kind": "allow_once"},
           {"optionId": "reject-once", "kind": "reject_once"}]


def grok_use_tool(session, tool_name):
    """Grok 1.0.88's session/request_permission for a use_tool call, as it sends it."""
    raw = {"variant": "UseTool", "tool_name": tool_name, "tool_input": {"command": "date"}}
    return {"sessionId": session, "options": OPTIONS, "toolCall": {
        "toolCallId": "call-1", "kind": "other", "title": tool_name, "rawInput": raw,
        "_meta": {"x.ai/tool": {"version": 1, "name": "use_tool", "kind": "use_tool", "namespace": "grok_build"}}}}


CHOICES = [{"choiceId": "allow_once", "decision": "approved", "scope": "once"},
           {"choiceId": "allow_session", "decision": "approvedForSession", "scope": "session"},
           {"choiceId": "allow_local_mcp_tool", "decision": "approvedPolicyAmendment", "scope": "localPersistent"},
           {"choiceId": "abort", "decision": "abort", "scope": "once", "acceptsFeedback": True}]


def muse_request(session, tool_name, kind="tool"):
    """Muse 1.4.25's approval/request params for a session MCP tool call."""
    return {"sessionId": session, "approvalId": "ap-1", "toolName": tool_name, "rawArgs": '{"command":"date"}',
            "subject": {"kind": kind, "toolName": tool_name}, "availableChoices": CHOICES,
            "currentRequirementId": {"approvalId": "ap-1", "sourceIndex": 0}}


class GrokPermission(unittest.TestCase):
    def test_use_tool_of_a_served_tool_is_allowed_once(self):
        self.assertEqual(permission(grok_use_tool("s", "nexus_project__project_shell"), "s", {COMMAND}),
                         {"outcome": "selected", "optionId": "allow-once"})

    def test_anything_else_is_rejected_without_ending_the_turn(self):
        cancelled = {"outcome": "selected", "optionId": "reject-once"}
        self.assertEqual(permission(grok_use_tool("s", "nexus_project__project_shell"), "other", {COMMAND}), cancelled)
        self.assertEqual(permission(grok_use_tool("s", "nexus_project__project_shell"), "s", set()), cancelled)
        self.assertEqual(permission(grok_use_tool("s", "other__project_shell"), "s", {COMMAND}), cancelled)
        self.assertEqual(permission(grok_use_tool("s", "bind_local_session"), "s", {COMMAND}), cancelled)
        params = grok_use_tool("s", "nexus_project__project_shell")
        params["toolCall"]["_meta"]["x.ai/tool"]["name"] = "run_terminal_cmd"
        self.assertEqual(permission(params, "s", {COMMAND}), cancelled)


    def test_without_a_reject_option_the_prompt_is_cancelled(self):
        params = grok_use_tool("s", "bind_local_session")
        params["options"] = OPTIONS[:2]
        self.assertEqual(permission(params, "s", {COMMAND}), {"outcome": "cancelled"})


class MuseApproval(unittest.TestCase):
    def test_served_tool_is_allowed_once(self):
        self.assertEqual(muse_choice(muse_request("s", "mcp__nexus__project_shell"), "s", {COMMAND}), "allow_once")

    def test_anything_else_is_rejected(self):
        for params, session, tools in ((muse_request("s", "mcp__nexus__project_shell"), "other", {COMMAND}),
                                       (muse_request("s", "mcp__nexus__project_shell"), "s", set()),
                                       (muse_request("s", "mcp__other__project_shell"), "s", {COMMAND}),
                                       (muse_request("s", "mcp__nexus__project_shell", "shell"), "s", {COMMAND})):
            self.assertEqual(muse_choice(params, session, tools), "abort")

    def test_unmatched_actions_come_to_the_driver(self):
        # Under denyUnmatched Muse's policy denied the served tools before the driver was asked.
        from nexus_rpc import backends
        self.assertEqual(backends.MUSE_APPROVAL, "promptUnmatched")

    def test_the_driver_answers_and_decides(self):
        """Rpc answers Muse's approval/request with a receipt, decides it, and keeps the decide's answer out."""
        request = {"jsonrpc": "2.0", "id": 7, "method": "approval/request",
                   "params": muse_request("s", "mcp__nexus__project_shell")}
        event = {"jsonrpc": "2.0", "method": "approval/resolved", "params": {"sessionId": "s"}}

        class Out:
            def __init__(self, lines):
                self.lines = [json.dumps(line).encode() + b"\n" for line in lines]

            async def readline(self):
                return self.lines.pop(0) if self.lines else b""

        class In:
            def __init__(self):
                self.sent = []

            def write(self, data):
                self.sent.append(json.loads(data))

            async def drain(self):
                pass

        class Proc:
            stdin = In()
            stdout = Out([request, {"jsonrpc": "2.0", "id": DECIDE + "1", "result": {}}, event])

        rpc = Rpc(Proc())
        rpc.project_session, rpc.project_methods = "s", {COMMAND}
        self.assertEqual(asyncio.run(rpc.read())["method"], "approval/resolved")
        receipt, decide = Proc.stdin.sent
        self.assertEqual(receipt, {"jsonrpc": "2.0", "id": 7, "result": {}})
        self.assertEqual(decide["method"], "approval/decide")
        self.assertEqual(decide["id"], DECIDE + "1")
        self.assertEqual({k: v for k, v in decide["params"].items() if k != "commandId"},
                         {"sessionId": "s", "approvalId": "ap-1", "choiceId": "allow_once",
                          "requirementId": {"approvalId": "ap-1", "sourceIndex": 0}})


class ProjectDefault(unittest.TestCase):
    def test_every_limited_rpc_harness_gets_the_project_by_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            for harness in ("antigravity", "grok", "muse"):
                self.assertTrue(project_enabled(harness, "cwd", tmp, None), harness)
                self.assertTrue(project_enabled(harness, "cwd", tmp, tmp), harness)
                self.assertFalse(project_enabled(harness, None, tmp, tmp), harness)
                self.assertFalse(project_enabled(harness, "cwd", tmp, str(Path(tmp).parent)), harness)
            self.assertFalse(project_enabled("codex", "cwd", tmp, tmp))


class LaunchSettings(unittest.TestCase):
    def test_grok_gets_a_private_temporary_directory_it_may_write(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "account"
            home.mkdir(mode=0o700)
            grok_account._prepare(home, bus=True)
            env = process_env("grok", home)
            self.assertEqual(env["TMPDIR"], str(home / ".grok/tmp"))
            self.assertTrue((home / ".grok/tmp").is_dir())
            self.assertEqual((home / ".grok/tmp").stat().st_mode & 0o777, 0o700)
            # The sandbox writes only DATA, the account's .grok: the temporary directory lies inside it.
            self.assertIn("(allow file-read* file-write* (subpath (param \"DATA\")))", grok_account._SANDBOX)

    def test_grok_profile_with_the_served_tools_declares_the_meta_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "account"
            home.mkdir(mode=0o700)
            grok_account._prepare(home, bus=True)
            agent = (home / "nexus-bus-agent.md").read_text()
            self.assertIn("    - id: GrokBuild:search_tool\n    - id: GrokBuild:use_tool\n", agent)
            self.assertIn("named: [nexus_project]", agent)
            grok_account._prepare(home)
            self.assertNotIn("search_tool", (home / "nexus-agent.md").read_text())

    def test_grok_may_fork_for_the_tool_socket(self):
        # The profile text only: the sandbox itself is never run here, so the platform check is stood in for.
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(grok_account.sys, "platform", "darwin"), \
                mock.patch.object(grok_account.Path, "is_file", return_value=True):
            home = Path(tmp) / "account"
            home.mkdir(mode=0o700)
            with_socket = grok_account._command("/bin/cat", home, Path(tmp) / "mcp")
            without = grok_account._command("/bin/cat", home)
            self.assertIn("(allow process-fork)", with_socket[with_socket.index("-p") + 1])
            self.assertNotIn("(allow process-fork)", without[without.index("-p") + 1])

    def test_muse_trusts_its_private_room_so_session_tools_are_admitted(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            os.chmod(home, 0o700)
            command = muse_account.chat_command("/bin/muse", home, home / "room")
            self.assertEqual(command[:3], ["/bin/muse", "serve", "--trust-workspace"])
            self.assertIn("run.toolset=[]", command)


if __name__ == "__main__":
    unittest.main()
