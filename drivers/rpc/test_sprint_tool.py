"""nexus_sprint (nexus_rpc/sprint_tool.py): the server's binding becomes nexus-sprint's context, the request goes as
given, nova-sprint's refusal comes back as written, and the call logs its verb and exit. The helper is a fake: the
subprocess call is replaced, so nothing runs."""
import io
import json
import re
import subprocess
import unittest
from unittest import mock

from nexus_rpc import sprint_tool, tool_helper


class SprintTool(unittest.TestCase):
    def call(self, code, out, err, arguments):
        ran = subprocess.CompletedProcess([], code, out, err)
        log = io.StringIO()
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ran) as run, \
                mock.patch.object(tool_helper.sys, "stderr", log):
            result = sprint_tool.call(("/srv/bin/nexus-sprint", "stella", "/srv/services.json"), arguments)
        return run, log.getvalue(), result

    def test_the_binding_is_the_context_and_the_request_goes_as_given(self):
        run, log, result = self.call(0, b"TAKEN c1@2\n", b"", {"action": "take", "args": ["c1@2", "--json"]})
        self.assertEqual(run.call_args.args[0], ["/srv/bin/nexus-sprint", "mcp-call", "stella", "/srv/services.json"])
        self.assertEqual(run.call_args.kwargs["input"], b'{"action":"take","args":["c1@2","--json"]}')
        self.assertEqual(run.call_args.kwargs["env"], {})
        self.assertEqual(run.call_args.kwargs["timeout"], 615)
        self.assertEqual(log, "nexus-mcp: nexus-sprint take exit 0\n")
        self.assertEqual(result, {"isError": False, "content": [{"type": "text", "text": "TAKEN c1@2\n"}]})

    def test_a_refusal_comes_back_as_nova_sprint_wrote_it(self):
        err = b"SPRINT REFUSED take: not dealt to this row\nnova-sprint exited 1\n"
        _, log, result = self.call(1, b"", err, {"action": "take", "args": ["c9@1"]})
        self.assertEqual(log, "nexus-mcp: nexus-sprint take exit 1\n")
        self.assertEqual(result, {"isError": True, "content": [{"type": "text", "text": err.decode().strip()}]})

    def test_a_two_word_verb_is_logged_whole_and_never_its_arguments(self):
        _, log, _ = self.call(0, b"", b"", {"action": "stream add", "args": ["secret-stream", "--repo", "o/r"]})
        self.assertEqual(log, "nexus-mcp: nexus-sprint stream add exit 0\n")

    def test_the_schema_offers_no_service_verb_and_no_acting_name(self):
        action = sprint_tool.TOOL["inputSchema"]["properties"]["action"]
        verb, service = re.compile(action["pattern"]), re.compile(action["not"]["pattern"])
        allowed = lambda text: verb.match(text) is not None and service.match(text) is None
        for refused in ("run", "worker", "dash", "run x", "Take", "take --as", "a b c d", ""):
            self.assertFalse(allowed(refused), refused)
        self.assertTrue(allowed("runner") and allowed("dashboard"))
        # Every verb nova-sprint has, and one it adds later (work add), with no change here.
        for ok in ("take", "finish", "next", "hook", "land", "judge", "stream add", "policy set", "friend set",
                   "work add", "runner"):
            self.assertTrue(allowed(ok), ok)
        self.assertEqual(set(sprint_tool.TOOL["inputSchema"]["properties"]), {"action", "args", "stdin"})

    def test_no_pattern_uses_lookaround(self):
        # Go RE2 harnesses (Emma) refuse a whole toolbox over one lookahead in one schema pattern.
        def patterns(node):
            if isinstance(node, dict):
                for key, value in node.items():
                    if key == "pattern":
                        yield value
                    yield from patterns(value)
            elif isinstance(node, list):
                for value in node:
                    yield from patterns(value)
        for pattern in patterns(sprint_tool.TOOL["inputSchema"]):
            self.assertNotRegex(pattern, r"\(\?[=!<]", pattern)

    def test_the_admin_mark_and_the_directory_go_as_the_driver_gave_them(self):
        ran = subprocess.CompletedProcess([], 0, b"", b"")
        with mock.patch.object(tool_helper.subprocess, "run", return_value=ran) as run, \
                mock.patch.object(tool_helper.sys, "stderr", io.StringIO()):
            sprint_tool.call(("/srv/bin/nexus-sprint", "--admin", "rowan", "/srv/services.json", "/w/rowan"), {"action": "next"})
        self.assertEqual(run.call_args.args[0],
                         ["/srv/bin/nexus-sprint", "mcp-call", "--admin", "rowan", "/srv/services.json", "/w/rowan"])

    def test_the_secrets_exec_line_goes_to_the_log_never_to_the_ai(self):
        line = b"SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\n"
        run, log, result = self.call(1, b"", line + b"SPRINT REFUSED take: no\nnova-sprint exited 1\n", {"action": "take", "args": ["c1@1"]})
        self.assertEqual(result["content"][0]["text"], "SPRINT REFUSED take: no\nnova-sprint exited 1")
        self.assertIn("nexus-mcp: nexus-sprint SECRETS EXEC STARTING as=studio keys=3 cmd=nova-sprint\n", log)
        _, log, result = self.call(0, b"TAKEN c1@1\n", line, {"action": "take", "args": ["c1@1"]})
        self.assertEqual(result["content"][0]["text"], "TAKEN c1@1\n")
        self.assertIn("SECRETS EXEC STARTING as=studio", log)

    def test_the_work_board_verbs_pass_as_written(self):
        verb = re.compile(sprint_tool.TOOL["inputSchema"]["properties"]["action"]["pattern"])
        for action, args in (("work add", ["a title", "--note", "text", "--for", "kim"]), ("work next", []),
                             ("work done", ["w1", "--result", "one line"]), ("work block", ["w1", "--on", "a key"]),
                             ("work unblock", ["w1"]), ("work list", ["--blocked", "--all"]),
                             ("work drop", ["w1", "--reason", "why"]), ("work renew", ["w1"])):
            self.assertIsNotNone(verb.match(action), action)
            run, log, _ = self.call(0, b"", b"", {"action": action, "args": args})
            self.assertEqual(json.loads(run.call_args.kwargs["input"]), {"action": action, "args": args})
            self.assertEqual(log, f"nexus-mcp: nexus-sprint {action} exit 0\n")


if __name__ == "__main__":
    unittest.main()
