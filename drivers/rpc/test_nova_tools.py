"""nexus_fleet, nexus_sandbox and nexus_go_cache_clean (nexus_rpc/nova_tool.py), with a fake runner: no process,
clock, socket or network. Each case fails if its mapping is planted wrong."""
import asyncio
import io
import pathlib
import json
import unittest
from types import SimpleNamespace
from unittest import mock

from nexus_rpc import nova_tool, served
from nexus_rpc.backends import served_methods
from nexus_rpc.project_tools import progress_to

HELPER, WALL = "/srv/nexus/bin/nexus-nova", "/srv/nexus/bin/nexus-sandbox"


class Recorder:
    """A fake process runner: records the command and body, streams its lines to progress, returns its exit."""

    def __init__(self, code, lines):
        self.code, self.lines, self.calls = code, lines, []

    async def __call__(self, command, body, progress, timeout=None):
        self.calls.append((command, json.loads(body)))
        for line in self.lines:
            if progress:
                await progress(line)
        return self.code, "".join(line + "\n" for line in self.lines)


class NovaTools(unittest.IsolatedAsyncioTestCase):
    async def call(self, name, arguments, code=0, lines=("ok",), progress=None, sandbox=WALL):
        run = Recorder(code, list(lines))
        log = io.StringIO()
        with mock.patch.object(nova_tool.sys, "stderr", log):
            result = await nova_tool.call(HELPER, sandbox, name, arguments, progress, run)
        return run.calls, result, log.getvalue()

    async def test_each_tool_runs_its_nexus_nova_tool_with_the_arguments_as_given(self):
        for name, arguments, command in (
                ("nexus_fleet", {"action": "health", "args": ["--check", "--", "-l", "hetzner2"]},
                 [HELPER, "mcp-call", "fleet"]),
                ("nexus_sandbox", {"action": "run", "read": ["/r"], "netDeny": True, "argv": ["/bin/true"]},
                 [HELPER, "mcp-call", "sandbox", WALL]),
                ("nexus_go_cache_clean", {"action": "dry-run", "cache": "/c/go-build"},
                 [HELPER, "mcp-call", "go-cache-clean"])):
            with self.subTest(name=name):
                calls, result, _ = await self.call(name, arguments)
                self.assertEqual(calls, [(command, arguments)])
                self.assertEqual(result, {"isError": False, "content": [{"type": "text", "text": "Exit 0\nok\n"}]})

    async def test_nexus_sandbox_tells_the_helper_the_work_directory(self):
        """t-fa-sandbox-probe (Aurora): the AI's work directory follows the sandbox, so a run that names no directory
        runs there, read only (tools/nova main.go); no other tool gets it."""
        for name, command in (("nexus_sandbox", [HELPER, "mcp-call", "sandbox", WALL, "/work"]),
                              ("nexus_fleet", [HELPER, "mcp-call", "fleet"]),
                              ("nexus_go_cache_clean", [HELPER, "mcp-call", "go-cache-clean"])):
            with self.subTest(name=name):
                run = Recorder(0, ["ok"])
                with mock.patch.object(nova_tool.sys, "stderr", io.StringIO()):
                    await nova_tool.call(HELPER, WALL, name, {"action": "run", "argv": ["uname", "-a"]}, None, run,
                                         work_dir=pathlib.Path("/work"))
                self.assertEqual(run.calls[0][0], command)
        self.assertEqual(nova_tool.argv(HELPER, "nexus_sandbox", WALL), [HELPER, "mcp-call", "sandbox", WALL])

    async def test_nexus_fleet_tells_the_helper_the_admin_mark_and_the_grants_from_the_server(self):
        binding = ("/srv/nexus/bin/nexus-config", "/srv/nexus/server/fleet-config", "stella", "/work", "1.main")
        self.assertEqual(nova_tool.fleet_context(False, None), [])
        self.assertEqual(nova_tool.fleet_context(True, None), ["--admin"])
        self.assertEqual(nova_tool.fleet_context(False, binding), ["/srv/nexus/server/fleet-config", "stella"])
        self.assertEqual(nova_tool.fleet_context(True, binding), ["--admin", "/srv/nexus/server/fleet-config", "stella"])
        fleet = nova_tool.fleet_context(True, binding)
        for name, command in (("nexus_fleet", [HELPER, "mcp-call", "fleet", *fleet]),
                              ("nexus_sandbox", [HELPER, "mcp-call", "sandbox", WALL]),
                              ("nexus_go_cache_clean", [HELPER, "mcp-call", "go-cache-clean"])):
            with self.subTest(name=name):
                run = Recorder(0, ["ok"])
                with mock.patch.object(nova_tool.sys, "stderr", io.StringIO()):
                    await nova_tool.call(HELPER, WALL, name, {"action": "plays"}, None, run, fleet=fleet)
                self.assertEqual(run.calls[0][0], command)

    async def test_the_command_exit_and_message_pass_through(self):
        for code, line in ((1, "nova-fleet: health: ansible-playbook exit 2"), (2, "nexus-nova: fleet: action: bad"),
                           (125, "SANDBOX REFUSED landlock unavailable")):
            with self.subTest(code=code):
                _, result, log = await self.call("nexus_fleet", {"action": "health"}, code, [line])
                self.assertTrue(result["isError"])
                self.assertEqual(result["content"][0]["text"], f"Exit {code}\n{line}\n")
                self.assertEqual(log, f"nexus-mcp: nexus-nova fleet health exit {code}\n")

    async def test_the_log_line_never_holds_an_argument(self):
        _, _, log = await self.call("nexus_sandbox", {"action": "run", "argv": ["/bin/echo", "hunter2"]})
        self.assertEqual(log, "nexus-mcp: nexus-nova sandbox run exit 0\n")

    async def test_output_streams_to_progress_line_by_line(self):
        seen = []

        async def progress(line):
            seen.append(line)
        await self.call("nexus_fleet", {"action": "up"}, 0, ["PLAY [join]", "TASK [x]", "PLAY RECAP"], progress)
        self.assertEqual(seen, ["PLAY [join]", "TASK [x]", "PLAY RECAP"])

    async def test_progress_notifications_carry_the_callers_token(self):
        sent = []

        async def send(message):
            sent.append(json.loads(json.dumps(message)))
        self.assertIsNone(progress_to(send, {}))
        self.assertIsNone(progress_to(send, {"_meta": {"progressToken": True}}))
        progress = progress_to(send, {"_meta": {"progressToken": "t1"}})
        await progress("PLAY [health]")
        await progress("PLAY RECAP")
        self.assertEqual(sent, [
            {"jsonrpc": "2.0", "method": "notifications/progress", "params": {"progressToken": "t1", "progress": 1, "message": "PLAY [health]"}},
            {"jsonrpc": "2.0", "method": "notifications/progress", "params": {"progressToken": "t1", "progress": 2, "message": "PLAY RECAP"}}])

    async def test_run_keeps_the_end_of_a_long_output_and_streams_every_line(self):
        lines = [f"{'x' * 40} line {i}".encode() + b"\n" for i in range(5000)]

        class Proc:
            pid, returncode = 4242, None
            stdin = SimpleNamespace(write=lambda b: None, close=lambda: None)
            stdout = SimpleNamespace(readline=mock.AsyncMock(side_effect=[*lines, b""]))

            async def wait(self):
                self.returncode = 1
                return 1
        seen = []

        async def progress(line):
            seen.append(line)
        with mock.patch.object(nova_tool.asyncio, "create_subprocess_exec", mock.AsyncMock(return_value=Proc())) as spawn:
            code, text = await nova_tool._run([HELPER, "mcp-call", "fleet"], b"{}", progress, served.lever("nexus_fleet")[0])
        self.assertEqual(spawn.call_args.args, (HELPER, "mcp-call", "fleet"))
        self.assertEqual(code, 1)
        self.assertEqual(len(seen), 5000)
        self.assertTrue(text.startswith("[earlier output cut]\n"))
        self.assertTrue(text.endswith("line 4999\n"))
        self.assertLessEqual(len(text.encode()), nova_tool.KEEP + 64)

    def test_served_without_a_packaged_sandbox_is_fleet_and_go_cache_clean(self):
        self.assertEqual([t["name"] for t in nova_tool.listed(WALL)], ["nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"])
        self.assertEqual([t["name"] for t in nova_tool.listed(None)], ["nexus_fleet", "nexus_go_cache_clean"])
        turn = SimpleNamespace(nova=HELPER, sandbox=None)
        self.assertEqual(served_methods(turn), {"nexus_fleet", "nexus_go_cache_clean"})
        self.assertEqual(served_methods(SimpleNamespace()), set())

    def test_a_project_turn_may_run_every_tool_it_is_listed(self):
        # Johnny's (Grok) turn ended on Studio, 2026-11-29, when his nexus_github call was refused: the approval set
        # lacked the GitHub, ssh and sprint tools the server listed him.
        from nexus_rpc.project_tools import listed_tools
        turn = SimpleNamespace(harness="grok", project_enabled=True, sprint=("/s", "johnny", "/srv/services.json"),
                               vault=("/v",), reserve=("/r",), nova=HELPER, sandbox=WALL, native_bus=True, bus_status=True)
        served = served_methods(turn)
        for name in ("project_shell", "nexus_github", "nexus_ssh", "nexus_sprint", "nexus_registry", "nexus_reserve"):
            self.assertIn(name, served)
        listed = listed_tools(shell=True, broker={"ai": "johnny"}, sprint=turn.sprint, vault=turn.vault,
                              reserve=turn.reserve, nova=HELPER, sandbox=WALL, query_bus=True, native_send=True,
                              child_batch=True)  # #2044: a Grok turn is listed nexus_child_batch (driver.py)
        self.assertEqual(served, {tool["name"] for tool in listed})


if __name__ == "__main__":
    unittest.main()
