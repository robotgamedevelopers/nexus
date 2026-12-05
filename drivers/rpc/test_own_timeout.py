"""The AI sets its own timeout on a tool that waits or runs, up to a high ceiling (roadmap t-fh-own-timeout; arXiv
2612.02442: "Handing back a decision works only if the model also receives the lever for it"). tools.json's timeoutArg
is the one definition of each tool's default and ceiling; the schema every harness is shown carries the argument, and a
call that runs out says so, with the limit it had and how to ask for more. No real time: the deadline is made by a seam
a test can fire at once, and nothing here waits."""
import asyncio
import io
import json
import pathlib
import tempfile
import unittest
from unittest import mock

import tool_schemas
from nexus_rpc import broker_tools, nova_tool, project_tools, served

# Every tool whose call waits or runs for a time the AI can set, by the schema's key. project_shell is the rpc
# harnesses' own shell (Claude runs commands in its own, whose timeout it sets itself).
LEVERS = ("project_shell", "nexus_ssh", "nexus_github", "nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean")
CEILING = 14400


class Conformance(unittest.TestCase):
    def test_every_lever_has_one_ceiling_and_a_margin_for_the_drivers_wait(self):
        for key in LEVERS:
            default, ceiling = served.lever(key)
            self.assertEqual(ceiling, CEILING, key)
            self.assertTrue(1 <= default <= ceiling, key)
            self.assertEqual(served.timeout(key), ceiling + 60, key)

    def test_every_harness_is_shown_the_argument_with_the_same_ceiling_and_says_it_in_words(self):
        # tool_schemas.listings() is what Codex, Grok, Antigravity and Muse are each shown (the one rpc listing).
        shown = {}
        for listing, tools in tool_schemas.listings().items():
            for tool in tools:
                shown.setdefault(tool["name"], []).append((listing, tool))
        for key in LEVERS:
            default, ceiling = served.lever(key)
            self.assertIn(key, shown, f"{key} is in no listing")
            for listing, tool in shown[key]:
                arg = tool["inputSchema"]["properties"].get("timeoutSeconds")
                self.assertIsNotNone(arg, f"{listing}: {key} has no timeoutSeconds")
                self.assertEqual(arg["type"], "integer", key)
                self.assertEqual(arg["maximum"], ceiling, f"{listing}: {key}")
                for words in (tool["description"], arg["description"]):
                    self.assertIn(str(ceiling), words, f"{listing}: {key} does not say its ceiling")
                self.assertIn(str(default), tool["description"] + arg["description"], key)

    def test_a_lever_missing_from_a_harness_wiring_is_found(self):
        # The check above refuses what it is for: a listing whose schema lost the argument.
        tool = served.tool("nexus_ssh")
        del tool["inputSchema"]["properties"]["timeoutSeconds"]
        self.assertIsNone(tool["inputSchema"]["properties"].get("timeoutSeconds"))
        tool = served.tool("nexus_ssh")
        tool["inputSchema"]["properties"]["timeoutSeconds"]["maximum"] = 3600
        self.assertNotEqual(tool["inputSchema"]["properties"]["timeoutSeconds"]["maximum"], served.lever("nexus_ssh")[1])

    def test_codex_waits_for_a_tool_as_long_as_the_longest_ceiling(self):
        from nexus_rpc import codex_account
        self.assertGreaterEqual(codex_account.TOOL_TIMEOUT_SECONDS, CEILING + 60)


class Shell(unittest.IsolatedAsyncioTestCase):
    async def run_shell(self, command, timeout=None, fire=False):
        seen = []

        def limit(seconds):
            seen.append(seconds)
            return asyncio.timeout(0 if fire else None)

        with tempfile.TemporaryDirectory() as tmp:
            root = pathlib.Path(tmp).resolve()
            result = await project_tools.shell(None, root, root, command, timeout=timeout, limit=limit)
        return result, seen

    async def test_the_default_and_the_ais_own_timeout_reach_the_deadline(self):
        result, seen = await self.run_shell("echo ok")
        self.assertEqual(seen, [served.lever("project_shell")[0]])
        self.assertEqual(result["content"][0]["text"], "Exit 0\nok\n")
        _, seen = await self.run_shell("echo ok", timeout=7200)
        self.assertEqual(seen, [7200])

    async def test_a_timeout_outside_the_range_is_refused_before_the_command_runs(self):
        for bad in (0, -1, CEILING + 1, True, "60", 1.5):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    await self.run_shell("echo never", timeout=bad)

    async def test_a_command_that_runs_out_is_stopped_and_the_result_says_so_with_the_limit(self):
        result, seen = await self.run_shell("sleep 30", timeout=90, fire=True)
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertEqual(seen, [90])
        self.assertTrue(text.startswith("Timed out: the command was stopped"), text)
        self.assertIn("timeoutSeconds of 90 s", text)
        self.assertIn(f"up to {CEILING}", text)
        self.assertNotIn("Exit ", text.split("\n")[0])


class Nova(unittest.IsolatedAsyncioTestCase):
    async def call(self, name, arguments, raises=False):
        seen = []

        async def run(command, body, progress, timeout=None):
            seen.append((json.loads(body), timeout))
            if raises:
                raise TimeoutError
            return 0, "ok\n"

        with mock.patch.object(nova_tool.sys, "stderr", io.StringIO()):
            result = await nova_tool.call("/h/nexus-nova", "/h/nexus-sandbox", name, arguments, None, run)
        return result, seen

    async def test_the_argument_is_the_drivers_and_never_goes_to_the_helper(self):
        for name in ("nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean"):
            default = served.lever(name)[0]
            _, seen = await self.call(name, {"action": "x"})
            self.assertEqual(seen, [({"action": "x"}, default)], name)
            arguments = {"action": "x", "timeoutSeconds": 3600}
            _, seen = await self.call(name, arguments)
            self.assertEqual(seen, [({"action": "x"}, 3600)], name)
            self.assertIn("timeoutSeconds", arguments, "the caller's arguments are not changed")

    async def test_a_timeout_outside_the_range_is_refused_and_a_call_that_ran_out_says_so(self):
        for bad in (0, CEILING + 1, True, "60"):
            result, seen = await self.call("nexus_fleet", {"action": "x", "timeoutSeconds": bad})
            self.assertTrue(result["isError"], bad)
            self.assertEqual(seen, [], bad)
        result, _ = await self.call("nexus_fleet", {"action": "up", "timeoutSeconds": 120}, raises=True)
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertIn("Timed out", text)
        self.assertIn("timeoutSeconds of 120 s", text)
        self.assertIn(f"up to {CEILING}", text)


class Broker(unittest.TestCase):
    def call(self, name, arguments, answer):
        seen = []

        async def runner(argv, cwd, timeout=None):
            seen.append(timeout)
            return answer

        async def ssh(arguments, home, cwd, registry, tmp=()):
            return ["/usr/bin/true"], None

        with tempfile.TemporaryDirectory() as home, mock.patch("sys.stderr"):
            result = asyncio.run(broker_tools.call(name, arguments, ai="a", home=home, runner=runner, ssh=ssh,
                                                   job=lambda: "0123456789abcdef"))
        return result, seen

    def test_the_ceiling_and_defaults_are_tools_jsons(self):
        self.assertEqual((broker_tools.JOB_SECONDS, broker_tools.JOB_MAX_SECONDS), served.lever("nexus_ssh"))
        self.assertEqual((broker_tools.GH_SECONDS, broker_tools.GH_MAX_SECONDS), served.lever("nexus_github"))

    def test_a_gh_command_takes_the_ais_timeout_and_says_when_it_ran_out(self):
        result, seen = self.call("nexus_github", {"args": ["run", "list"]}, (0, b"ok", False))
        self.assertEqual(seen, [broker_tools.GH_SECONDS])
        result, seen = self.call("nexus_github", {"args": ["run", "watch", "1"], "timeoutSeconds": 7200}, (0, b"ok", False))
        self.assertEqual(seen, [7200])
        result, seen = self.call("nexus_github", {"args": ["run", "watch", "1"], "timeoutSeconds": 900}, (None, b"", False))
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertIn("Timed out", text)
        self.assertIn("timeoutSeconds of 900 s", text)
        self.assertIn(f"up to {CEILING}", text)
        for bad in (0, CEILING + 1, True, "9"):
            result, seen = self.call("nexus_github", {"args": ["run", "list"], "timeoutSeconds": bad}, (0, b"", False))
            self.assertTrue(result["isError"], bad)
            self.assertEqual(seen, [], bad)

    def test_a_job_that_is_still_running_says_its_call_timed_out_and_the_command_did_not(self):
        job = "0123456789abcdef"
        result, seen = self.call("nexus_ssh", {"action": "run", "host": "h", "command": "make", "timeoutSeconds": CEILING},
                                 (0, f"nexus-job-started {job}\nnexus-job-running {job} 4\nhalf".encode(), False))
        text = result["content"][0]["text"]
        self.assertEqual(seen, [CEILING + broker_tools.JOB_SLACK])
        self.assertFalse(result["isError"])
        self.assertIn(f"timeoutSeconds of {CEILING} s ran out (timed out; the command did not)", text)
        self.assertIn(f"up to {CEILING}", text)
        self.assertIn("Nothing was stopped", text)

    def test_a_copy_that_runs_out_is_stopped_and_says_so(self):
        result, seen = self.call("nexus_ssh", {"action": "copy_from", "host": "h", "remote": "/x", "path": "x",
                                               "timeoutSeconds": 30}, (None, b"", False))
        self.assertEqual(seen, [30])
        self.assertIn("timeoutSeconds of 30 s", result["content"][0]["text"])


if __name__ == "__main__":
    unittest.main()
