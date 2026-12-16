"""The AI sets its own timeout on a tool that waits or runs, of any length (roadmap t-fh-own-timeout; arXiv 2612.02442:
"Handing back a decision works only if the model also receives the lever for it"; Glenn, 2026-12-05: "A tool timeout
should be whatever length of time you want to set. There doesn't need to be a limit."). tools.json's timeoutArg is the
one definition of each tool's default and the driver's margin past it; the schema every harness is shown carries the
argument with no maximum, nothing in a driver cuts a call before its own seconds, and a call that runs out says "Timed
out" with the limit it had. No real time: the deadline is made by a seam a test can fire at once, and nothing waits."""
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
LEVERS = ("project_shell", "nexus_ssh", "nexus_github", "nexus_fleet", "nexus_sandbox", "nexus_go_cache_clean",
          "nexus_secrets", "nexus_registry")
# Far past any ceiling a tool ever had (14400, 3600, 600): a year, and more than a float can hold.
YEAR = 365 * 24 * 3600
HUGE = 10**400


class Conformance(unittest.TestCase):
    def test_no_lever_has_a_ceiling_and_each_has_a_default_and_a_margin(self):
        for key in LEVERS:
            default, margin = served.lever(key)
            self.assertGreaterEqual(default, 1, key)
            self.assertGreater(margin, 0, key)
            self.assertNotIn("max", served._TOOLS[key]["timeoutArg"], key)
            # The driver's wait with no timeoutSeconds covers the default; with one, it follows it, however long.
            # nexus_secrets takes it for exec, nexus_registry's calls are action registry (registry_tool).
            action = {"nexus_secrets": {"action": "exec"}, "nexus_registry": {"action": "registry"}}.get(key, {})
            self.assertGreaterEqual(served.wait(key, action), default, key)
            self.assertEqual(served.wait(key, {**action, "timeoutSeconds": YEAR}), YEAR + margin, key)
            self.assertEqual(served.wait(key, {**action, "timeoutSeconds": HUGE}), served.FOREVER, key)

    def test_seconds_takes_any_whole_number_from_one_up_and_says_what_it_takes(self):
        self.assertEqual(served.seconds(None, 600), 600)
        for good in (1, 14401, YEAR, HUGE):
            self.assertEqual(served.seconds(good, 600), good)
        self.assertEqual(served.seconds(0, 150, lowest=0), 0)
        for bad in (0, -1, 1.5, "60", True, [60]):
            with self.assertRaises(ValueError) as said:
                served.seconds(bad, 600)
            self.assertIn("1 or more", str(said.exception), bad)
            self.assertIn("no upper limit", str(said.exception), bad)
        self.assertEqual(served.deadline(YEAR), YEAR)
        self.assertEqual(served.deadline(HUGE), served.FOREVER)
        self.assertIsNone(served.deadline(None), "no default deadline (nexus_ssh login) is none, never an error")
        float(served.FOREVER)  # a deadline the clock can hold

    def test_every_harness_is_shown_the_argument_with_no_maximum_and_says_it_in_words(self):
        # tool_schemas.listings() is what Codex, Grok, Antigravity and Muse are each shown (the one rpc listing).
        shown = {}
        for listing, tools in tool_schemas.listings().items():
            for tool in tools:
                shown.setdefault(tool["name"], []).append((listing, tool))
        for key in LEVERS:
            default, _ = served.lever(key)
            self.assertIn(key, shown, f"{key} is in no listing")
            for listing, tool in shown[key]:
                arg = tool["inputSchema"]["properties"].get("timeoutSeconds")
                self.assertIsNotNone(arg, f"{listing}: {key} has no timeoutSeconds")
                self.assertEqual(arg["type"], "integer", key)
                self.assertNotIn("maximum", arg, f"{listing}: {key} has a ceiling")
                self.assertIn("no upper limit", arg["description"], f"{listing}: {key} does not say it has no ceiling")
                self.assertIn(str(default), tool["description"] + arg["description"], key)

    def test_no_ceiling_anywhere_in_tools_json(self):
        # No timeoutSeconds argument of any tool has a maximum, lever or not.
        for key, spec in served._TOOLS.items():
            arg = spec.get("inputSchema", {}).get("properties", {}).get("timeoutSeconds")
            if arg is not None:
                self.assertNotIn("maximum", arg, key)

    def test_codex_never_cuts_a_call_before_its_own_timeout(self):
        from nexus_rpc import codex_account
        self.assertEqual(codex_account.TOOL_TIMEOUT_SECONDS, served.FOREVER)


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
        _, seen = await self.run_shell("echo ok", timeout=YEAR)
        self.assertEqual(seen, [YEAR])
        _, seen = await self.run_shell("echo ok", timeout=HUGE)
        self.assertEqual(seen, [served.FOREVER], "past what a float holds: no deadline, never an overflow")

    async def test_a_timeout_that_is_no_whole_number_from_one_up_is_refused_before_the_command_runs(self):
        for bad in (0, -1, True, "60", 1.5):
            with self.subTest(bad=bad):
                with self.assertRaises(ValueError):
                    await self.run_shell("echo never", timeout=bad)

    async def test_a_command_that_runs_out_is_stopped_and_the_result_says_so_with_the_limit(self):
        result, seen = await self.run_shell("sleep 30", timeout=90, fire=True)
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertEqual(seen, [90])
        self.assertTrue(text.startswith("Timed out after 90 s (the limit), killed: the command was stopped"), text)
        self.assertIn("no upper limit", text)
        self.assertNotIn("fail", text.lower())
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
            arguments = {"action": "x", "timeoutSeconds": YEAR}
            _, seen = await self.call(name, arguments)
            self.assertEqual(seen, [({"action": "x"}, YEAR)], name)
            self.assertIn("timeoutSeconds", arguments, "the caller's arguments are not changed")

    async def test_a_bad_timeout_is_refused_and_a_call_that_ran_out_says_so(self):
        for bad in (0, -5, True, "60", 2.5):
            result, seen = await self.call("nexus_fleet", {"action": "x", "timeoutSeconds": bad})
            self.assertTrue(result["isError"], bad)
            self.assertIn("1 or more", result["content"][0]["text"], bad)
            self.assertEqual(seen, [], bad)
        result, _ = await self.call("nexus_fleet", {"action": "up", "timeoutSeconds": 120}, raises=True)
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertIn("Timed out after 120 s (the limit), killed", text)
        self.assertIn("no upper limit", text)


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

    def test_the_defaults_are_tools_jsons(self):
        self.assertEqual(broker_tools.JOB_SECONDS, served.lever("nexus_ssh")[0])
        self.assertEqual(broker_tools.GH_SECONDS, served.lever("nexus_github")[0])
        self.assertFalse(hasattr(broker_tools, "JOB_MAX_SECONDS"))

    def test_a_gh_command_takes_the_ais_timeout_and_says_when_it_ran_out(self):
        result, seen = self.call("nexus_github", {"args": ["run", "list"]}, (0, b"ok", False))
        self.assertEqual(seen, [broker_tools.GH_SECONDS])
        result, seen = self.call("nexus_github", {"args": ["run", "watch", "1"], "timeoutSeconds": YEAR}, (0, b"ok", False))
        self.assertEqual(seen, [YEAR])
        result, seen = self.call("nexus_github", {"args": ["run", "watch", "1"], "timeoutSeconds": 900}, (None, b"", False))
        text = result["content"][0]["text"]
        self.assertTrue(result["isError"])
        self.assertIn("Timed out after 900 s (the limit), killed", text)
        self.assertIn("no upper limit", text)
        self.assertNotIn("fail", text.lower())
        for bad in (0, -1, True, "9"):
            result, seen = self.call("nexus_github", {"args": ["run", "list"], "timeoutSeconds": bad}, (0, b"", False))
            self.assertTrue(result["isError"], bad)
            self.assertEqual(seen, [], bad)

    def test_a_job_that_is_still_running_says_its_call_timed_out_and_the_command_did_not(self):
        job = "0123456789abcdef"
        result, seen = self.call("nexus_ssh", {"action": "run", "host": "h", "command": "make", "timeoutSeconds": YEAR},
                                 (0, f"nexus-job-started {job}\nnexus-job-running {job} 4\nhalf".encode(), False))
        text = result["content"][0]["text"]
        self.assertEqual(seen, [YEAR + broker_tools.JOB_SLACK])
        self.assertFalse(result["isError"])
        self.assertIn(f"timeoutSeconds of {YEAR} s ran out (timed out; the command did not)", text)
        self.assertIn("no upper limit", text)
        self.assertIn("Nothing was stopped", text)

    def test_a_copy_that_runs_out_is_stopped_and_says_so(self):
        result, seen = self.call("nexus_ssh", {"action": "copy_from", "host": "h", "remote": "/x", "path": "x",
                                               "timeoutSeconds": 30}, (None, b"", False))
        self.assertEqual(seen, [30])
        self.assertIn("Timed out after 30 s (the limit), killed", result["content"][0]["text"])

    def test_a_wait_past_what_sh_counts_is_sent_as_forever(self):
        self.assertIn(f" {served.FOREVER} ", broker_tools.job_command("wait", "0123456789abcdef", HUGE) + " ")
        self.assertIn(f" {YEAR}", broker_tools.job_command("wait", "0123456789abcdef", YEAR))


class Helper(unittest.TestCase):
    def test_a_helper_call_waits_for_its_own_timeout_and_says_when_it_ran_out(self):
        from nexus_rpc import tool_helper
        seen = []

        def run(argv, **kwargs):
            seen.append(kwargs["timeout"])
            raise tool_helper.subprocess.TimeoutExpired(argv, kwargs["timeout"])

        with mock.patch.object(tool_helper.subprocess, "run", run), mock.patch("sys.stderr"):
            result = tool_helper.call("/h/nexus-secrets", {"action": "exec", "timeoutSeconds": YEAR}, tool="nexus_secrets")
        self.assertEqual(seen, [YEAR + served.lever("nexus_secrets")[1]])
        self.assertTrue(result["isError"])
        self.assertTrue(result["content"][0]["text"].startswith(f"Timed out after {seen[0]} s (the limit), killed"))
        with mock.patch.object(tool_helper.subprocess, "run", run), mock.patch("sys.stderr"):
            tool_helper.call("/h/nexus-secrets", {"action": "names"}, tool="nexus_secrets")
        self.assertEqual(seen[-1], served.timeout("nexus_secrets", "names"))


if __name__ == "__main__":
    unittest.main()
