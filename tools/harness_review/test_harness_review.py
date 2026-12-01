"""Unit tests for tools/harness_review/harness_review.py. Nothing real runs: git, gh and nova-bus go through a fake
runner, time is an argument, and the only files are the repository's paths.txt and files in each test's own
temporary directory."""
import contextlib
import io
import json
import os
import tempfile
import unittest
from datetime import datetime, timedelta, timezone

import harness_review as hr

HERE = os.path.dirname(os.path.abspath(__file__))
RULES = hr.load_rules(os.path.join(HERE, "paths.txt"))
ASKED = datetime(2026, 12, 1, 12, 0, tzinfo=timezone.utc)

SCHEMA_DIFF = """\
diff --git a/drivers/rpc/nexus_rpc/sprint_tool.py b/drivers/rpc/nexus_rpc/sprint_tool.py
index 1111111..2222222 100644
--- a/drivers/rpc/nexus_rpc/sprint_tool.py
+++ b/drivers/rpc/nexus_rpc/sprint_tool.py
@@ -10,7 +10,7 @@ TOOL = {
     "inputSchema": {"type": "object", "properties": {
-        "action": {"type": "string", "pattern": "^(?!run)[a-z]+$"},
+        "action": {"type": "string", "pattern": "^[a-z]+$"},
     }}}
@@ -40,3 +40,4 @@ def call(args):
     helper = find()
+    log("called")
     return helper(args)
"""

HANDLER_ONLY_DIFF = """\
diff --git a/drivers/rpc/nexus_rpc/sprint_tool.py b/drivers/rpc/nexus_rpc/sprint_tool.py
index 1111111..2222222 100644
--- a/drivers/rpc/nexus_rpc/sprint_tool.py
+++ b/drivers/rpc/nexus_rpc/sprint_tool.py
@@ -40,3 +40,4 @@ def call(args):
     helper = find()
+    log("called")
     return helper(args)
"""

# The hunk of the change that fixed the pattern Antigravity refused (2026-12-01): the pattern is a module constant the
# schema names, not a line of the schema itself.
CONSTANT_DIFF = """\
diff --git a/drivers/rpc/nexus_rpc/sprint_tool.py b/drivers/rpc/nexus_rpc/sprint_tool.py
index 7e0deed1..391b8ee4 100644
--- a/drivers/rpc/nexus_rpc/sprint_tool.py
+++ b/drivers/rpc/nexus_rpc/sprint_tool.py
@@ -2,10 +2,11 @@
 from .tool_helper import call as call_helper
 
 NAME = "nexus_sprint"
-VERB = r"^(?!(?:run|worker|dash)(?: |$))[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"
+VERB = r"^[a-z][a-z-]{0,31}( [a-z][a-z-]{0,31}){0,2}$"
 TOOL = {
"""

TS_SCHEMA_DIFF = """\
diff --git a/drivers/claude/src/sprint.ts b/drivers/claude/src/sprint.ts
index 1111111..2222222 100644
--- a/drivers/claude/src/sprint.ts
+++ b/drivers/claude/src/sprint.ts
@@ -5,3 +5,3 @@ export function sprintTool() {
-        action: z.string().regex(/^(?!run)[a-z]+$/u),
+        action: z.string().regex(/^[a-z]+$/u),
"""


def harnesses(paths, diff=""):
    return {h: sorted(r) for h, r in hr.affected(RULES, paths, diff).items()}


class FakeRunner:
    """Answers each command by the first key that is a prefix of its argv; records every call and its input."""

    def __init__(self, answers):
        self.answers = answers
        self.calls = []

    def __call__(self, argv, input=None):
        self.calls.append((list(argv), input))
        for prefix, answer in self.answers:
            if list(argv[:len(prefix)]) == list(prefix):
                return answer(argv, input) if callable(answer) else answer
        return (127, "", f"fake runner: nothing answers {argv}")


def pr_answers(diff, names, comments=()):
    view = json.dumps({"number": 577, "title": "Tool schemas checked", "url": "https://github.com/o/nexus/pull/577"})
    return [
        (["gh", "pr", "view", "577", "--json", "number,title,url"], (0, view, "")),
        (["gh", "pr", "view", "577", "--json", "comments"], (0, json.dumps({"comments": list(comments)}), "")),
        (["gh", "pr", "diff", "577", "--name-only"], (0, "\n".join(names) + "\n", "")),
        (["gh", "pr", "diff", "577"], (0, diff, "")),
        (["gh", "pr", "comment", "577"], (0, "https://github.com/o/nexus/pull/577#issuecomment-1\n", "")),
        (["nova-secrets", "exec"], (0, "nexus/ada 1796003830024-0\n", "")),
    ]


class PathMapping(unittest.TestCase):
    def test_each_harness_has_its_own_files(self):
        own = {
            "drivers/claude/src/driver.ts": ["claude"],
            "drivers/claude/package.json": ["claude"],
            "drivers/rpc/nexus_rpc/codex_account.py": ["codex"],
            "drivers/rpc/nexus_rpc/grok_account.py": ["grok"],
            "drivers/rpc/nexus_rpc/antigravity_account.py": ["antigravity"],
            "drivers/rpc/nexus_rpc/muse_account.py": ["muse"],
            "drivers/rpc/test_antigravity_account.py": ["antigravity"],
            "drivers/rpc/fixtures/grok-1.0.88-task-wait.json": ["grok"],
        }
        for path, expect in own.items():
            with self.subTest(path=path):
                self.assertEqual(sorted(harnesses([path])), expect)

    def test_files_every_rpc_harness_runs_name_the_four(self):
        four = ["antigravity", "codex", "grok", "muse"]
        for path in ("drivers/rpc/nexus_rpc/driver.py", "drivers/rpc/nexus_rpc/backends.py",
                     "drivers/rpc/nexus_rpc/catalog.py", "drivers/rpc/nexus_rpc/project_tools.py",
                     "drivers/rpc/nexus_rpc/tool_helper.py", "drivers/rpc/nexus_rpc/toolkit.py",
                     "drivers/rpc/nexus_rpc/account_runtime.py", "drivers/rpc/pyproject.toml"):
            with self.subTest(path=path):
                self.assertEqual(sorted(harnesses([path])), four)

    def test_the_shared_contract_names_all_five(self):
        for path in ("src/driver/protocol.h", "src/driver/protocol.cpp", "docs/driver-protocol.md",
                     "tests/driver/tool_cases.json", "src/server/driver_table.cpp", "drivers/rpc/tool_schemas.py",
                     "drivers/claude/test/dump-tools.ts", "tools/schemacheck/check.go", ".github/tool-schemas.sh"):
            with self.subTest(path=path):
                self.assertEqual(sorted(harnesses([path])), sorted(hr.HARNESSES))

    def test_a_tool_schema_changed_in_one_driver_names_all_five(self):
        got = harnesses(["drivers/rpc/nexus_rpc/sprint_tool.py"], SCHEMA_DIFF)
        self.assertEqual(sorted(got), sorted(hr.HARNESSES))
        self.assertIn("drivers/rpc/nexus_rpc/sprint_tool.py (tool schema)", got["claude"])
        got = harnesses(["drivers/rpc/nexus_rpc/sprint_tool.py"], CONSTANT_DIFF)
        self.assertEqual(sorted(got), sorted(hr.HARNESSES))
        got = harnesses(["drivers/claude/src/sprint.ts"], TS_SCHEMA_DIFF)
        self.assertEqual(sorted(got), sorted(hr.HARNESSES))

    def test_a_tool_file_changed_outside_its_schema_names_its_driver_only(self):
        got = harnesses(["drivers/rpc/nexus_rpc/sprint_tool.py"], HANDLER_ONLY_DIFF)
        self.assertEqual(sorted(got), ["antigravity", "codex", "grok", "muse"])

    def test_an_unrelated_path_names_none(self):
        self.assertEqual(harnesses(["src/window/tabs.cpp", "README.md", "docs/roadmap.sexp", "models/Hello.tla"]), {})

    def test_reasons_carry_every_path(self):
        got = harnesses(["drivers/rpc/nexus_rpc/grok_account.py", "drivers/rpc/nexus_rpc/driver.py"])
        self.assertEqual(got["grok"], ["drivers/rpc/nexus_rpc/driver.py", "drivers/rpc/nexus_rpc/grok_account.py"])
        self.assertEqual(got["codex"], ["drivers/rpc/nexus_rpc/driver.py"])

    def test_a_rule_naming_an_unknown_harness_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "paths.txt")
            with open(path, "w") as f:
                f.write("path drivers/x/** gemini\n")
            with self.assertRaises(hr.Failure) as caught:
                hr.load_rules(path)
            self.assertIn("gemini", str(caught.exception))
            self.assertIn("paths.txt:1", str(caught.exception))

    def test_affected_reads_git_against_the_base(self):
        runner = FakeRunner([
            (["git", "diff", "--name-only", "origin/main...HEAD"], (0, "drivers/rpc/nexus_rpc/antigravity_account.py\n", "")),
            (["git", "diff", "origin/main...HEAD"], (0, "", "")),
        ])
        out = io.StringIO()
        code = hr.main(["affected", "--base", "origin/main"], runner=runner, out=out, rules=RULES)
        self.assertEqual(code, 0)
        self.assertEqual(out.getvalue(), "antigravity\tdrivers/rpc/nexus_rpc/antigravity_account.py\n")

    def test_affected_markdown_says_who_is_owed(self):
        runner = FakeRunner([
            (["git", "diff", "--name-only"], (0, "drivers/rpc/nexus_rpc/antigravity_account.py\n", "")),
            (["git", "diff"], (0, "", "")),
        ])
        out = io.StringIO()
        hr.main(["affected", "--base", "HEAD^1", "--markdown"], runner=runner, out=out, rules=RULES)
        self.assertIn("Harness review owed: antigravity (paths drivers/rpc/nexus_rpc/antigravity_account.py)",
                      out.getvalue())
        runner = FakeRunner([(["git", "diff"], (0, "README.md\n", ""))])
        out = io.StringIO()
        hr.main(["affected", "--base", "HEAD^1", "--markdown"], runner=runner, out=out, rules=RULES)
        self.assertIn("No harness review owed", out.getvalue())

    def test_a_git_failure_says_its_cause_and_fix(self):
        runner = FakeRunner([(["git"], (128, "", "fatal: bad revision 'nope...HEAD'"))])
        err = io.StringIO()
        code = hr.main(["affected", "--base", "nope"], runner=runner, out=io.StringIO(), err=err, rules=RULES)
        self.assertEqual(code, 1)
        self.assertIn("bad revision", err.getvalue())
        self.assertIn("fetch", err.getvalue())


class Asking(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.reviewers = os.path.join(self.dir.name, "reviewers")
        with open(self.reviewers, "w") as f:
            f.write("# harness bus-name\nantigravity ada\nantigravity nexus/bea\nclaude cy\n")

    def tearDown(self):
        self.dir.cleanup()

    def ask(self, *extra, names=("drivers/rpc/nexus_rpc/antigravity_account.py",), diff=""):
        runner = FakeRunner(pr_answers(diff, names))
        out = io.StringIO()
        code = hr.main(["ask", "--pr", "577", "--reviewers", self.reviewers, "--as", "lander", *extra],
                       runner=runner, out=out, err=io.StringIO(), rules=RULES, now=ASKED)
        return code, out.getvalue(), runner

    def test_the_message_says_why_and_exactly_how_to_answer(self):
        code, text, runner = self.ask()
        self.assertEqual(code, 0)
        self.assertIn("harness review #577 antigravity: please review", text)
        self.assertIn("Tool schemas checked", text)
        self.assertIn("https://github.com/o/nexus/pull/577", text)
        self.assertIn("drivers/rpc/nexus_rpc/antigravity_account.py", text)
        self.assertIn("nexus_bus_send", text)
        self.assertIn("to: lander", text)
        self.assertIn("harness review #577 antigravity: approve", text)
        self.assertIn("harness review #577 antigravity: concerns", text)
        self.assertIn("13:00 UTC", text)
        self.assertEqual([c for c, _ in runner.calls if c[:2] == ["nova-secrets", "exec"]], [])
        self.assertEqual([c for c, _ in runner.calls if c[:3] == ["gh", "pr", "comment"]], [])
        self.assertIn("antigravity: ada, bea", text)

    def test_the_message_carries_the_schema_hunks_and_the_stat(self):
        code, text, _ = self.ask(names=("drivers/rpc/nexus_rpc/sprint_tool.py",), diff=SCHEMA_DIFF)
        self.assertEqual(code, 0)
        self.assertIn("drivers/rpc/nexus_rpc/sprint_tool.py | +2 -1", text)
        self.assertIn('+        "action": {"type": "string", "pattern": "^[a-z]+$"},', text)
        self.assertIn("harness review #577 claude: please review", text)

    def test_schema_hunks_come_first_and_survive_the_cut(self):
        noise = ("diff --git a/drivers/rpc/tool_schemas.py b/drivers/rpc/tool_schemas.py\n"
                 "--- a/drivers/rpc/tool_schemas.py\n+++ b/drivers/rpc/tool_schemas.py\n@@ -1,1 +1,4000 @@\n" +
                 "".join(f"+check{i} = {i}\n" for i in range(4000)))
        _, text, _ = self.ask(names=("drivers/rpc/tool_schemas.py", "drivers/rpc/nexus_rpc/sprint_tool.py"),
                              diff=noise + SCHEMA_DIFF)
        self.assertIn('+        "action": {"type": "string", "pattern": "^[a-z]+$"},', text)
        self.assertIn("cut:", text)

    def test_a_long_diff_is_cut_and_says_so(self):
        big = SCHEMA_DIFF + "".join(f"+    x{i} = {i}\n" for i in range(4000))
        _, text, _ = self.ask(names=("drivers/rpc/nexus_rpc/sprint_tool.py",), diff=big)
        for message in text.split(hr.SEPARATOR):
            self.assertLess(len(message.encode()), hr.BODY_LIMIT + 2048)
        self.assertIn("cut:", text)

    def test_send_goes_to_each_ai_over_the_bus_and_one_comment_is_posted(self):
        os.environ["NOVA_BUS_REDIS"] = "127.0.0.1:6379"
        self.addCleanup(os.environ.pop, "NOVA_BUS_REDIS", None)
        code, _, runner = self.ask("--send")
        self.assertEqual(code, 0)
        sends = [(c, i) for c, i in runner.calls if c[:2] == ["nova-secrets", "exec"]]
        self.assertEqual([c[c.index("--to") + 1] for c, _ in sends], ["nexus/ada", "nexus/bea"])
        argv, body = sends[0]
        self.assertEqual(argv[:6], ["nova-secrets", "exec", "--only", "NOVA_BUS_PASSWORD", "--", "nova-bus"])
        self.assertEqual(argv[6:10], ["send", "--as", "lander", "--to"])
        self.assertEqual(argv[-3:], ["--", "harness review #577 antigravity: please review", "-"])
        self.assertIn("nexus_bus_send", body)
        comments = [i for c, i in runner.calls if c[:3] == ["gh", "pr", "comment"]]
        self.assertEqual(len(comments), 1)
        self.assertIn("antigravity: ada, bea", comments[0])
        self.assertIn("2026-12-01 12:00 UTC", comments[0])
        self.assertIn("does not wait past one hour", comments[0])
        self.assertIn("harness-review ask harness=antigravity names=ada,bea at=2026-12-01T12:00:00Z", comments[0])

    def test_send_without_the_bus_endpoint_refuses_before_anything_is_sent(self):
        os.environ.pop("NOVA_BUS_REDIS", None)
        code, _, runner = self.ask("--send")
        self.assertEqual(code, 1)
        self.assertEqual([c for c, _ in runner.calls if c[0] in ("nova-secrets", "nova-bus")], [])
        self.assertEqual([c for c, _ in runner.calls if c[:3] == ["gh", "pr", "comment"]], [])

    def test_a_harness_with_no_reviewer_is_said_not_asked(self):
        os.environ["NOVA_BUS_REDIS"] = "127.0.0.1:6379"
        self.addCleanup(os.environ.pop, "NOVA_BUS_REDIS", None)
        code, text, runner = self.ask("--send", names=("drivers/rpc/nexus_rpc/codex_account.py",))
        self.assertEqual(code, 0)
        self.assertIn("codex: no AI on this harness in the reviewers file", text)
        comments = [i for c, i in runner.calls if c[:3] == ["gh", "pr", "comment"]]
        self.assertEqual(len(comments), 1)
        self.assertIn("codex: no AI on this harness", comments[0])


class Status(unittest.TestCase):
    ASK = {"body": "<!-- harness-review ask harness=antigravity names=ada,bea at=2026-12-01T12:00:00Z -->",
           "createdAt": "2026-12-01T12:00:03Z"}

    def status(self, minutes, *comments):
        runner = FakeRunner(pr_answers("", [], comments=[self.ASK, *comments]))
        out = io.StringIO()
        code = hr.main(["status", "--pr", "577"], runner=runner, out=out, rules=RULES,
                       now=ASKED + timedelta(minutes=minutes))
        return code, out.getvalue()

    def verdict(self, name, verdict):
        return {"body": f"<!-- harness-review verdict harness=antigravity from={name} verdict={verdict} "
                        f"at=2026-12-01T12:20:00Z -->\nwords", "createdAt": "2026-12-01T12:20:01Z"}

    def test_at_59_minutes_it_waits(self):
        code, text = self.status(59)
        self.assertEqual(code, 0)
        self.assertIn("antigravity", text)
        self.assertIn("asked 2026-12-01 12:00 UTC", text)
        self.assertIn("waiting, 1 min left", text)

    def test_at_61_minutes_with_no_verdict_it_proceeds(self):
        code, text = self.status(61)
        self.assertEqual(code, 0)
        self.assertIn("no verdict within 1 h: proceed", text)

    def test_every_asked_ai_approving_is_approved(self):
        _, text = self.status(30, self.verdict("ada", "approve"), self.verdict("bea", "approve"))
        self.assertIn("antigravity: approved", text)

    def test_one_approval_waits_for_the_others_until_the_hour(self):
        _, text = self.status(30, self.verdict("ada", "approve"))
        self.assertIn("waiting, 30 min left", text)
        self.assertIn("ada approve", text)
        _, text = self.status(61, self.verdict("ada", "approve"))
        self.assertIn("approved by ada; no verdict from bea within 1 h: proceed", text)

    def test_concerns_are_raised_even_after_an_approval(self):
        _, text = self.status(61, self.verdict("ada", "approve"), self.verdict("bea", "concerns"))
        self.assertIn("concerns raised: read them", text)

    def test_no_ask_says_so(self):
        runner = FakeRunner(pr_answers("", [], comments=[]))
        out = io.StringIO()
        code = hr.main(["status", "--pr", "577"], runner=runner, out=out, rules=RULES, now=ASKED)
        self.assertEqual(code, 0)
        self.assertIn("no harness review asked on #577", out.getvalue())

    def test_a_gh_failure_is_exit_1_with_its_cause(self):
        runner = FakeRunner([(["gh"], (4, "", "gh: To get started with GitHub CLI, please run:  gh auth login"))])
        err = io.StringIO()
        code = hr.main(["status", "--pr", "577"], runner=runner, out=io.StringIO(), err=err, rules=RULES, now=ASKED)
        self.assertEqual(code, 1)
        self.assertIn("gh auth login", err.getvalue())


class Recording(unittest.TestCase):
    def test_a_verdict_is_posted_in_the_ais_own_words_marked_as_theirs(self):
        with tempfile.TemporaryDirectory() as d:
            words = os.path.join(d, "verdict.txt")
            with open(words, "w") as f:
                f.write("The pattern compiles under RE2 now.\nagy took the toolbox.\n")
            runner = FakeRunner(pr_answers("", []))
            code = hr.main(["record", "--pr", "577", "--from", "nexus/ada", "--harness", "antigravity",
                            "--verdict", "approve", "--text", words],
                           runner=runner, out=io.StringIO(), rules=RULES, now=ASKED + timedelta(minutes=20))
        self.assertEqual(code, 0)
        posted = [i for c, i in runner.calls if c[:3] == ["gh", "pr", "comment"]]
        self.assertEqual(len(posted), 1)
        body = posted[0]
        self.assertIn("harness-review verdict harness=antigravity from=ada verdict=approve at=2026-12-01T12:20:00Z", body)
        self.assertIn("from ada", body)
        self.assertIn("> The pattern compiles under RE2 now.\n> agy took the toolbox.", body)
        # The recorded verdict is what status reads.
        runner = FakeRunner(pr_answers("", [], comments=[
            Status.ASK, {"body": body, "createdAt": "2026-12-01T12:20:01Z"}]))
        out = io.StringIO()
        hr.main(["status", "--pr", "577"], runner=runner, out=out, rules=RULES, now=ASKED + timedelta(minutes=21))
        self.assertIn("ada approve", out.getvalue())

    def test_an_unknown_verdict_or_harness_is_a_usage_error(self):
        for args in (["--harness", "antigravity", "--verdict", "maybe"], ["--harness", "gemini", "--verdict", "approve"]):
            with self.subTest(args=args), contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as caught:
                    hr.main(["record", "--pr", "577", "--from", "ada", "--text", "x", *args],
                            runner=FakeRunner([]), out=io.StringIO(), rules=RULES, now=ASKED)
                self.assertEqual(caught.exception.code, 2)


if __name__ == "__main__":
    unittest.main()
