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

from nexus_rpc import antigravity_account, grok_account, muse_account
from nexus_rpc.account_runtime import process_env
from nexus_rpc.driver import DECIDE, Rpc, project_enabled, refused_line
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

    def test_a_refused_call_is_named_in_the_log_and_an_allowed_one_is_not(self):
        # Johnny, 2026-12-05: a sub-agent called Grok's open_page through use_tool; nexus refused that call, Grok ended
        # the sub-agent's turn, and nothing said which call it was.
        served = grok_use_tool("s", "nexus_project__project_shell")
        self.assertIsNone(refused_line(served, permission(served, "s", {COMMAND})))
        child = grok_use_tool("s", "open_page")
        child["toolCall"]["_meta"]["x.ai/requestingSessionId"] = "child"
        child["toolCall"]["rawInput"]["tool_input"] = {"url": "https://example.invalid/secret-path"}
        line = refused_line(child, permission(child, "s", {COMMAND}))
        self.assertEqual(line, "nexus-rpc-driver: refused open_page for a sub-agent: not a tool nexus serves to this "
                               "session; the harness may end that agent's turn over it")
        self.assertNotIn("secret-path", line)
        own = grok_use_tool("s", "bind\nlocal")
        self.assertIn("refused bind local: ", refused_line(own, permission(own, "s", {COMMAND})))
        self.assertIn("refused an unnamed tool", refused_line({}, {"outcome": "cancelled"}))

    def test_grok_takes_a_tool_answer_as_large_as_nexus_gives(self):
        # Grok cuts an MCP result at 20,000 bytes by default and keeps the rest under GROK_HOME, which the AI's shell
        # cannot read; nexus's own answer limit (the whole of a larger answer in the work dir) is let through whole.
        from nexus_rpc import account_runtime, result_cap
        env = process_env("grok", Path("/h"))
        self.assertGreaterEqual(int(env["GROK_MAX_MCP_OUTPUT_BYTES"]), 2 * result_cap.CAP)
        self.assertEqual(account_runtime.grok_mcp_output_bytes({result_cap.ENV: "answer=100000,head=8192"}), 200000)
        self.assertEqual(account_runtime.grok_mcp_output_bytes({result_cap.ENV: "nonsense"}), 2 * result_cap.CAP)
        self.assertNotIn("GROK_MAX_MCP_OUTPUT_BYTES", process_env("codex", Path("/h")))

    @staticmethod
    def grok_task(session, subagent_type=None):
        """Grok 1.0.88's session/request_permission before its task tool starts a sub-agent, as it sends it."""
        raw = {"variant": "Task", "prompt": "Run hostname with project_shell and report it.",
               "description": "hostname probe", "run_in_background": False, "task_id": None}
        if subagent_type is not None:
            raw["subagent_type"] = subagent_type
        return {"sessionId": session, "options": OPTIONS[1:], "toolCall": {
            "toolCallId": "call-5", "kind": "other", "title": "hostname probe", "rawInput": raw,
            "_meta": {"x.ai/tool": {"version": 1, "name": "task", "kind": "task", "namespace": "grok_build",
                                    "label": "Subagent", "read_only": False}, "x.ai/requestingSessionId": session}}}

    def test_a_worker_sub_agent_is_allowed_once(self):
        self.assertEqual(permission(self.grok_task("s", grok_account.WORKER), "s", {COMMAND}),
                         {"outcome": "selected", "optionId": "allow-once"})

    def test_a_sub_agent_of_any_other_type_is_rejected(self):
        # An omitted type starts Grok's general-purpose agent, which has every built-in tool.
        rejected = {"outcome": "selected", "optionId": "reject-once"}
        for params, session, tools in ((self.grok_task("s"), "s", {COMMAND}),
                                       (self.grok_task("s", "general-purpose"), "s", {COMMAND}),
                                       (self.grok_task("s", "explore"), "s", {COMMAND}),
                                       (self.grok_task("s", grok_account.WORKER), "other", {COMMAND}),
                                       (self.grok_task("s", grok_account.WORKER), "s", set())):
            self.assertEqual(permission(params, session, tools), rejected)
        params = self.grok_task("s", grok_account.WORKER)
        params["toolCall"]["_meta"]["x.ai/tool"]["name"] = "run_terminal_cmd"
        self.assertEqual(permission(params, "s", {COMMAND}), rejected)

    def test_a_sub_agents_served_tool_call_comes_on_the_parents_session(self):
        # Grok asks for the child's call on the parent's session and names the child in x.ai/requestingSessionId.
        params = grok_use_tool("s", "nexus_project__project_shell")
        params["toolCall"]["_meta"]["x.ai/requestingSessionId"] = "child"
        self.assertEqual(permission(params, "s", {COMMAND}), {"outcome": "selected", "optionId": "allow-once"})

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

    def test_grok_may_start_worker_sub_agents_with_its_own_tools_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "account"
            home.mkdir(mode=0o700)
            grok_account._prepare(home, bus=True)
            agent = (home / "nexus-bus-agent.md").read_text()
            # Grok refuses task without get_task_output and kill_task.
            for tool in ("task", "get_task_output", "wait_tasks", "kill_task"):
                self.assertIn(f"    - id: GrokBuild:{tool}\n", agent)
            # The worker type, among the user's agents in GROK_HOME: the parent's served tools, no spawn tool.
            worker = home / ".grok/agents" / (grok_account.WORKER + ".md")
            self.assertEqual(worker.stat().st_mode & 0o777, 0o600)
            text = worker.read_text()
            self.assertIn(f"name: {grok_account.WORKER}\n", text)
            self.assertIn("injectDefaultTools: false\n", text)
            self.assertIn("named: [nexus_project]", text)
            self.assertEqual(text.split("toolConfig:\n")[1].split("disallowedTools")[0].split(),
                             ["tools:", "-", "id:", "GrokBuild:read_file", "-", "id:", "GrokBuild:search_tool",
                              "-", "id:", "GrokBuild:use_tool"])
            self.assertIn("disallowedTools:\n  - GrokBuild:read_file\n", text)
            # The dialogue profile, without the served tools, has no spawn tool either.
            grok_account._prepare(home)
            self.assertNotIn("GrokBuild:task", (home / "nexus-agent.md").read_text())

    def test_grok_may_fork_for_the_tool_socket(self):
        # The profile text only: the sandbox itself is never run here, so the platform check is stood in for.
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(grok_account.sys, "platform", "darwin"), \
                mock.patch.object(grok_account, "LINUX", False), \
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


    @staticmethod
    def settings(command):
        """The -c settings of a muse serve command, by key, their JSON values parsed."""
        values = [command[i + 1] for i, arg in enumerate(command) if arg == "-c"]
        return {key: json.loads(value) for key, value in (v.split("=", 1) for v in values)}

    def test_muse_with_the_served_tools_may_start_sub_agents_and_nothing_else(self):
        # Muse 1.4.25 drops the session's MCP tools from any named run.toolset that lists a built-in one, so the
        # sub-agent tools come with the default toolset and every other built-in tool is excluded by name.
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            os.chmod(home, 0o700)
            command = muse_account.chat_command("/bin/muse", home, home / "room", project_socket=home / "mcp")
            self.assertEqual(command[:3], ["/bin/muse", "serve", "--trust-workspace"])
            self.assertNotIn("--preset", command)
            for flag in ("--disable-shell", "--disable-write", "--disable-request-user-input"):
                self.assertIn(flag, command)
            settings = self.settings(command)
            self.assertNotIn("run.toolset", settings)
            self.assertEqual(settings["run.subagent_delegation_mode"], "auto")
            self.assertEqual(settings["run.reminder_roster"], [])
            # Muse 1.4.25's default toolset (fixtures/muse-1.4.25-default-tools.json): what is left is the sub-agent
            # tools and write_todos, a plan in the session that Muse does not let a name exclude.
            default = json.loads((Path(__file__).parent / "fixtures/muse-1.4.25-default-tools.json").read_text())
            left = [t for t in default["tools"] if t not in settings["run.context_slimming.excluded_tool_names"]]
            self.assertEqual(left, [*muse_account.SUBAGENT_TOOLS, "write_todos"])
            agents_dir = home / "room" / ".agents" / "agents"
            self.assertEqual((home / "room" / ".agents").lstat().st_mode & 0o777, 0o700)
            self.assertEqual(agents_dir.lstat().st_mode & 0o777, 0o700)
            expected = {
                "general-purpose": ("muse-spark-1.3", "medium"),
                "spark": ("muse-spark-1.3", "medium"),
                "wonder": ("muse-wonder-1.0", "medium"),
            }
            self.assertEqual({p.stem for p in agents_dir.iterdir()}, set(expected))
            for name, (model, effort) in expected.items():
                path = agents_dir / f"{name}.md"
                info = path.lstat()
                self.assertEqual(info.st_mode & 0o777, 0o600)
                text = path.read_text(encoding="utf-8")
                front, body = text.split("---\n")[1], text.split("---\n", 2)[2]
                self.assertIn(f"name: {name}\n", front)
                self.assertIn(f"model: {model}\n", front)
                self.assertIn(f"effort: {effort}\n", front)
                self.assertNotIn("\ntools:", front)
                self.assertIn(muse_account.CHILD_TOOLS_NOTE, body)

    def test_muse_without_the_served_tools_has_no_tools(self):
        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp)
            os.chmod(home, 0o700)
            muse_account.chat_command("/bin/muse", home, home / "room", project_socket=home / "mcp")
            agents_dir = home / "room" / ".agents" / "agents"
            self.assertEqual(len(list(agents_dir.glob("*.md"))), 3)
            command = muse_account.chat_command("/bin/muse", home, home / "room")
            self.assertEqual(command[command.index("--preset") + 1], "empty")
            settings = self.settings(command)
            self.assertEqual(settings["run.toolset"], [])
            self.assertNotIn("run.subagent_delegation_mode", settings)
            self.assertEqual(list(agents_dir.glob("*.md")), [])

    def test_muse_room_agent_directories_refuse_symlinks_and_open_modes(self):
        from nexus_rpc.backends import Failure

        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "symlink-dot-agents"
            (home / "room").mkdir(parents=True, mode=0o700)
            elsewhere = Path(tmp) / "elsewhere"
            elsewhere.mkdir(mode=0o700)
            (home / "room" / ".agents").symlink_to(elsewhere)
            for sock in (home / "mcp", None):
                with self.assertRaises(Failure):
                    muse_account.chat_command("/bin/muse", home, home / "room", project_socket=sock)

        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "symlink-agents-leaf"
            (home / "room" / ".agents").mkdir(parents=True, mode=0o700)
            elsewhere = Path(tmp) / "elsewhere"
            elsewhere.mkdir(mode=0o700)
            (home / "room" / ".agents" / "agents").symlink_to(elsewhere)
            for sock in (home / "mcp", None):
                with self.assertRaises(Failure):
                    muse_account.chat_command("/bin/muse", home, home / "room", project_socket=sock)

        with tempfile.TemporaryDirectory() as tmp:
            home = Path(tmp) / "open-mode"
            agents = home / "room" / ".agents" / "agents"
            agents.mkdir(parents=True, mode=0o700)
            agents.chmod(0o755)
            for sock in (home / "mcp", None):
                with self.assertRaises(Failure):
                    muse_account.chat_command("/bin/muse", home, home / "room", project_socket=sock)

    def test_a_muse_sub_agents_served_tool_call_is_allowed_on_the_parents_session(self):
        # Muse 1.4.25 asks for a sub-agent's MCP call on the root session, the child named in subagentOrigin
        # (fixtures/muse-1.4.25-subagent-wait.json).
        recorded = json.loads((Path(__file__).parent / "fixtures/muse-1.4.25-subagent-wait.json").read_text())
        (params,) = [params for method, params, *_ in recorded["messages"] if method == "approval/request"]
        self.assertEqual(params["subagentOrigin"]["subagentId"], "subagent-1")
        self.assertEqual(muse_choice(params, recorded["session"], {COMMAND}), "allow_once")
        self.assertEqual(muse_choice(params, params["subagentOrigin"]["childSessionId"], {COMMAND}), "abort")

    def test_antigravity_may_start_worker_sub_agents_with_its_own_tools_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / ".agents"
            config.mkdir(mode=0o700)
            antigravity_account.write_project_agents(config)
            agent = (config / "agents/nexus-project/agent.md").read_text()
            front = agent.split("---\n")[1]
            self.assertIn("inheritMcp: true\n", front)
            # inheritCustomizations lets the profile see the room's agents; without it no sub-agent is listed.
            self.assertIn("inheritCustomizations: true\n", front)
            self.assertEqual(front.split("tools:\n")[1].split(),
                             ["-", "send_message", "-", "invoke_subagent", "-", "manage_subagents"])
            # define_subagent would make a type with Antigravity's read tools: never offered.
            self.assertNotIn("define_subagent", agent)
            worker = (config / "agents" / antigravity_account.WORKER / "agent.md").read_text()
            front = worker.split("---\n")[1]
            for line in (f"name: {antigravity_account.WORKER}", "mainAgent: false", "subagent: true",
                         'commandExecutionPolicy: "off"', "inheritMcp: true", "inheritCustomizations: false"):
                self.assertIn(line + "\n", front)
            self.assertEqual(front.split("tools:\n")[1].split(), ["-", "send_message"])

    def test_an_antigravity_worker_carries_the_standing_instructions_and_the_real_project(self):
        # Emma, 2026-12-02: a nexus-worker had no AGENTS.md (it inherits no customization, and the instructions are
        # the parent session's systemPrompt append), and was told the room was its workspace, outside its wall.
        standing = "Prefix\n\nHome checkout: /Users/x/home\n\n# AGENTS.md\n\nRULE-ALWAYS-TEST-FIRST"
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / ".agents"
            config.mkdir(mode=0o700)
            antigravity_account.write_project_agents(config, instructions=standing, project="/Users/x/work")
            worker = (config / "agents" / antigravity_account.WORKER / "agent.md").read_text()
            body = worker.split("---\n", 2)[2]
            self.assertIn("RULE-ALWAYS-TEST-FIRST", body)
            self.assertIn("Your assigned project is /Users/x/work", body)
            self.assertIn("not your project", body)
            main = (config / "agents/nexus-project/agent.md").read_text().split("---\n", 2)[2]
            # The main agent has them appended to its prompt already: its definition says where they come from.
            self.assertNotIn("RULE-ALWAYS-TEST-FIRST", main)
            self.assertIn("Your assigned project is /Users/x/work", main)
            self.assertIn("home checkout, /Users/x/home", main)
            self.assertIn("after a compaction", main)
            # The front matter is unchanged by the body.
            self.assertIn("inheritCustomizations: false\n", worker.split("---\n")[1])

    # The account's catalog as agy 1.6.0 listed it on 2026-12-18 (catalogs/accounts/antigravity-2/antigravity.json),
    # with Gemini Helium beside Hydrogen.
    CATALOG = {"order": ["gemini-4-neon", "gemini-4-carbon", "gemini-helium", "gemini-4-hydrogen",
                         "gemini-pro-orchestrator-neon", "claude-opus-5-5"],
               "models": {"gemini-4-neon": ["low", "medium", "high", "xhigh"], "gemini-4-carbon": ["low", "medium", "high"],
                          "gemini-helium": ["low", "medium", "high", "xhigh"],
                          "gemini-4-hydrogen": ["low", "medium", "high", "xhigh"],
                          "gemini-pro-orchestrator-neon": [], "claude-opus-5-5": ["low", "medium", "high"]},
               "default_efforts": {"gemini-4-neon": "high", "gemini-helium": "high", "claude-opus-5-5": "medium"}}

    def test_antigravity_worker_types_cover_every_offered_model_and_effort_default_medium(self):
        # Glenn, 2026-12-18: children in any of the AI's models, at any effort, default medium.
        types = antigravity_account.worker_types(self.CATALOG)
        self.assertEqual(types["nexus-worker-gemini-helium"], "gemini-helium-medium")
        for effort in ("low", "medium", "high", "xhigh"):
            self.assertEqual(types[f"nexus-worker-gemini-helium-{effort}"], f"gemini-helium-{effort}")
            self.assertEqual(types[f"nexus-worker-gemini-4-neon-{effort}"], f"gemini-4-neon-{effort}")
            self.assertEqual(types[f"nexus-worker-gemini-4-hydrogen-{effort}"], f"gemini-4-hydrogen-{effort}")
        self.assertEqual(types["nexus-worker-gemini-4-neon"], "gemini-4-neon-medium")
        self.assertEqual(types["nexus-worker-gemini-4-carbon"], "gemini-4-carbon-medium")
        self.assertNotIn("nexus-worker-gemini-4-carbon-xhigh", types)
        # A model with no effort levels runs as itself.
        self.assertEqual(types["nexus-worker-gemini-pro-orchestrator-neon"], "gemini-pro-orchestrator-neon")
        self.assertEqual(len(types), 4 + 1 + 3 + 1 + 4 + 1 + 4 + 1 + 1 + 3 + 1)
        # No medium: the model's default effort, else its first; a dotted id makes a hyphenated name; an unsafe id or
        # effort is never written.
        odd = antigravity_account.worker_types({
            "order": ["gemini-3.8-flash", "solo", "../evil", "x"],
            "models": {"gemini-3.8-flash": ["low", "high"], "solo": ["xhigh"], "../evil": ["low"], "x": ["lo w"]},
            "default_efforts": {"gemini-3.8-flash": "high"}})
        self.assertEqual(odd, {"nexus-worker-gemini-3-8-flash-low": "gemini-3.8-flash-low",
                               "nexus-worker-gemini-3-8-flash-high": "gemini-3.8-flash-high",
                               "nexus-worker-gemini-3-8-flash": "gemini-3.8-flash-high",
                               "nexus-worker-solo-xhigh": "solo-xhigh", "nexus-worker-solo": "solo-xhigh",
                               "nexus-worker-x": "x"})
        self.assertEqual(antigravity_account.worker_types(None), {})
        self.assertEqual(antigravity_account.worker_types({"models": "no"}), {})

    def test_antigravity_writes_a_typed_worker_per_model_and_removes_those_no_longer_offered(self):
        standing = "Home checkout: /Users/x/home\n\nRULE-ALWAYS-TEST-FIRST"
        with tempfile.TemporaryDirectory() as tmp:
            config = Path(tmp) / ".agents"
            config.mkdir(mode=0o700)
            agents = config / "agents"
            stale = agents / "nexus-worker-gemini-9-gone-high"
            stale.mkdir(parents=True, mode=0o700)
            (stale / "agent.md").write_text("old")
            keep = agents / "someone-else"
            keep.mkdir(mode=0o700)
            antigravity_account.write_project_agents(config, instructions=standing, project="/Users/x/work",
                                                     models=self.CATALOG)
            worker = (agents / "nexus-worker/agent.md").read_text()
            helium = (agents / "nexus-worker-gemini-helium/agent.md").read_text()
            front = helium.split("---\n")[1]
            self.assertIn("name: nexus-worker-gemini-helium\n", front)
            self.assertIn("model: gemini-helium-medium\n", front)
            for line in ("mainAgent: false", "subagent: true", 'commandExecutionPolicy: "off"', "inheritMcp: true",
                         "inheritCustomizations: false"):
                self.assertIn(line + "\n", front)
            self.assertEqual(front.split("tools:\n")[1].split(), ["-", "send_message"])
            # The same body as nexus-worker: the standing instructions and the real project.
            self.assertEqual(helium.split("---\n", 2)[2], worker.split("---\n", 2)[2])
            self.assertIn("RULE-ALWAYS-TEST-FIRST", helium)
            self.assertIn("model: gemini-4-carbon-low\n", (agents / "nexus-worker-gemini-4-carbon-low/agent.md").read_text())
            # nexus-worker itself stays the inherit type.
            self.assertNotIn("model:", worker.split("---\n")[1])
            self.assertFalse(stale.exists())
            self.assertTrue(keep.is_dir())
            # A model the account no longer offers loses its types; with no catalog, nothing is removed.
            antigravity_account.write_project_agents(config, models={"order": ["gemini-helium"],
                                                                     "models": {"gemini-helium": ["medium"]}})
            self.assertEqual(sorted(p.name for p in agents.iterdir()),
                             ["nexus-project", "nexus-worker", "nexus-worker-gemini-helium",
                              "nexus-worker-gemini-helium-medium", "someone-else"])
            antigravity_account.write_project_agents(config)
            self.assertTrue((agents / "nexus-worker-gemini-helium-medium/agent.md").is_file())

    def test_an_antigravity_sub_agents_served_tool_call_is_allowed_on_the_parents_session(self):
        # Antigravity 1.5.16 asks for a nexus-worker's MCP call on the parent's session, the child's conversation
        # in the toolCallId (fixtures/antigravity-1.5.16-subagent-spawn.json).
        recorded = json.loads((Path(__file__).parent / "fixtures/antigravity-1.5.16-subagent-spawn.json").read_text())
        (params,) = [params for method, params, *_ in recorded["messages"] if method == "session/request_permission"]
        self.assertEqual(permission(params, recorded["session"], {COMMAND}), {"outcome": "selected", "optionId": "allow"})
        self.assertEqual(permission(params, "other", {COMMAND}), {"outcome": "selected", "optionId": "deny"})
        self.assertEqual(permission(params, recorded["session"], set()), {"outcome": "selected", "optionId": "deny"})


if __name__ == "__main__":
    unittest.main()
