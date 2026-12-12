#!/usr/bin/env python3
"""The -everywhere verdict (.github/everywhere.py) over planted leg results, without the network: red only when a leg
finished red (or NEEDS is bad); a leg that did not finish is named by its true cause and leaves the check not verified,
with its title marker; passed only when every leg finished and passed. Run: python3 -I .github/everywhere_test.py"""
import io
import json
import os
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import everywhere  # noqa: E402

OWN = "app-ui-kit-everywhere"
# What merge tools match (nova-sprint's forge, app/edges): the title marker.
MARKER_RE = re.compile(r"^(?P<name>\S+) \(not verified: (?P<causes>[^()]*(?:\([^()]*\))?[^()]*)\)$")


def leg(name, conclusion, runner="amd-2-1", took=30, status="completed", steps=True):
    start = "2026-12-10T06:00:00Z"
    end = f"2026-12-10T06:{took // 60:02d}:{took % 60:02d}Z"
    return {"name": name, "status": status, "conclusion": conclusion, "runner_name": runner,
            "started_at": start, "completed_at": end, "steps": [{"name": "Set up job"}] if steps else []}


def needs(**results):
    return {k: {"result": v, "outputs": {}} for k, v in results.items()}


GREEN_NEEDS = needs(linux="success", macos="success", windows="success")
ALL_GREEN = [leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (macos)", "success"),
             leg("app-ui-kit (windows-msvc)", "success")]


def judge(legs, need_results, optional=()):
    return everywhere.judge(OWN, "2m", need_results, legs, list(optional))


def read(path):
    with open(path) as f:
        return f.read()


def bad(v):
    return [(r["name"], r["label"]) for r in v.red + v.unverified]


class Verdict(unittest.TestCase):
    def test_every_leg_passed(self):
        v = judge(ALL_GREEN, GREEN_NEEDS)
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", OWN))
        self.assertEqual(v.line, f"{OWN}: every leg passed (3)")

    def test_failed_leg_is_red(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")],
                  needs(linux="success", macos="success", windows="failure"))
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("app-ui-kit (windows-msvc)", "failed")])
        self.assertEqual(v.marker, "")

    def test_timeout_is_not_verified_never_red(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=120)],
                  needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-ui-kit (windows-msvc)", "timed out (limit 2m)")])
        self.assertEqual(v.title, f"{OWN} (not verified: 1 timed out at 2m)")
        self.assertNotIn("failed", v.line)
        self.assertNotIn("passed", v.line)

    def test_timed_out_conclusion(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "timed_out")], GREEN_NEEDS)
        self.assertEqual(v.marker, "not verified: 1 timed out at 2m")

    def test_no_runner_did_not_run_not_timed_out(self):
        # PR #1250: both Windows legs cancelled before any runner took them, called "timed out" and read as passed.
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0, steps=False),
                                   leg("app-ui-kit (windows-clang-cl)", "cancelled", runner=None, took=0, steps=False)],
                  needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-ui-kit (windows-clang-cl)", "did not run (no runner)"),
                                  ("app-ui-kit (windows-msvc)", "did not run (no runner)")])
        self.assertEqual(v.title, f"{OWN} (not verified: 2 did not run)")
        self.assertNotIn("timed out", v.line)

    def test_cancelled_before_start_did_not_run(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=200, steps=False)], GREEN_NEEDS)
        self.assertEqual(bad(v), [("app-ui-kit (windows-msvc)", "did not run (cancelled before start)")])
        self.assertEqual(v.marker, "not verified: 1 did not run")

    def test_cancelled_midway(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=40)], GREEN_NEEDS)
        self.assertEqual(bad(v), [("app-ui-kit (windows-msvc)", "cancelled (after 40s)")])
        self.assertEqual(v.marker, "not verified: 1 cancelled")

    def test_skipped_and_unfinished(self):
        v = judge([ALL_GREEN[0], leg("app-ui-kit (macos)", "skipped"),
                   leg("app-ui-kit (windows-msvc)", None, status="in_progress")],
                  needs(linux="success", macos="skipped", windows="success"))
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-ui-kit (macos)", "did not run (skipped)"),
                                  ("app-ui-kit (windows-msvc)", "did not finish (in_progress)")])
        self.assertEqual(v.marker, "not verified: 1 did not run, 1 did not finish")

    def test_red_and_not_verified_together_is_red(self):
        v = judge([leg("app-ui-kit (linux-gcc)", "failure"), leg("app-ui-kit (macos)", "cancelled", took=120),
                   ALL_GREEN[2]], needs(linux="failure", macos="cancelled", windows="success"))
        self.assertEqual(v.state, "red")
        self.assertEqual(v.marker, "not verified: 1 timed out at 2m")
        self.assertIn("red: failed: app-ui-kit (linux-gcc)", v.line)

    def test_marker_counts_every_cause_in_order(self):
        v = judge([leg("a", "cancelled", took=120), leg("b", "cancelled", runner=""), leg("c", "cancelled", runner=""),
                   leg("d", "cancelled", took=10), leg("e", None, status="queued")], GREEN_NEEDS)
        self.assertEqual(v.marker, "not verified: 1 timed out at 2m, 2 did not run, 1 cancelled, 1 did not finish")
        self.assertRegex(v.title, MARKER_RE)

    # Job 149575075440 (nexus#1327's run, core (windows-msvc)): "Core's tests" finished red at 23:13:46, every step had
    # completed by 23:13:51, and GitHub still concluded the job cancelled at 23:13:53 (2m03s, past the 2m limit).
    JOB_149575075440 = {
        "name": "core (windows-msvc)", "status": "completed", "conclusion": "cancelled",
        "runner_name": "captain-win-robotgamedevelopers-nexus-2",
        "started_at": "2026-12-10T23:11:50Z", "completed_at": "2026-12-10T23:13:53Z",
        "steps": [
            {"name": "Set up job", "number": 1, "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:11:50Z", "completed_at": "2026-12-10T23:11:52Z"},
            {"name": "Set up runner", "number": 2, "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:11:52Z", "completed_at": "2026-12-10T23:11:53Z"},
            {"name": "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 3,
             "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:11:53Z", "completed_at": "2026-12-10T23:12:04Z"},
            {"name": "Build core alone, with its checks", "number": 4, "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:12:04Z", "completed_at": "2026-12-10T23:13:12Z"},
            {"name": "Core's tests", "number": 5, "status": "completed", "conclusion": "failure",
             "started_at": "2026-12-10T23:13:12Z", "completed_at": "2026-12-10T23:13:46Z"},
            {"name": "Post Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 9,
             "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:13:46Z", "completed_at": "2026-12-10T23:13:49Z"},
            {"name": "Complete runner", "number": 10, "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:13:49Z", "completed_at": "2026-12-10T23:13:50Z"},
            {"name": "Complete job", "number": 11, "status": "completed", "conclusion": "success",
             "started_at": "2026-12-10T23:13:50Z", "completed_at": "2026-12-10T23:13:51Z"},
        ],
    }
    CORE_GREEN = [leg("core (linux-gcc)", "success"), leg("core (macos)", "success")]

    def test_cancelled_after_a_red_step_is_red(self):
        v = everywhere.judge("core-everywhere", "2m", needs(linux="success", macos="success", windows="cancelled"),
                             self.CORE_GREEN + [self.JOB_149575075440], [])
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("core (windows-msvc)", 'failed (step "Core\'s tests"; then cancelled at the limit)')])
        # The needed job's cancelled result is that red leg: no second, not-verified row for it, and no marker.
        self.assertEqual(v.marker, "")
        self.assertEqual(v.title, "core-everywhere")
        self.assertNotIn("needed job", " ".join(r["name"] for r in v.rows))

    def test_timed_out_after_a_red_step_is_red(self):
        job = dict(self.JOB_149575075440, conclusion="timed_out")
        v = everywhere.judge("core-everywhere", "2m", GREEN_NEEDS, self.CORE_GREEN + [job], [])
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("core (windows-msvc)", 'failed (step "Core\'s tests"; then timed out)')])

    def test_cancelled_with_every_step_green_is_timed_out(self):
        steps = [dict(st, conclusion="success") for st in self.JOB_149575075440["steps"]]
        job = dict(self.JOB_149575075440, steps=steps)
        v = everywhere.judge("core-everywhere", "2m", needs(linux="success", macos="success", windows="cancelled"),
                             self.CORE_GREEN + [job], [])
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("core (windows-msvc)", "timed out (limit 2m)")])
        self.assertEqual(v.title, "core-everywhere (not verified: 1 timed out at 2m)")

    def test_optional_red_leg_does_not_hide_a_cancelled_required_job(self):
        # The only red leg is optional, so it decides nothing; the required job "ios", cancelled with no leg of it
        # listed, still shows as not verified, and the check is never passed.
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")],
                  needs(linux="success", macos="success", windows="failure", ios="cancelled"),
                  optional=["app-ui-kit (windows-msvc)", "windows"])
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("ios (needed job; no leg of it listed)",
                                   "cancelled (timed out, no runner or cancelled)")])
        self.assertEqual(v.title, f"{OWN} (not verified: 1 cancelled)")

    def test_optional_cancelled_leg_does_not_hide_a_cancelled_required_job(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", runner="", steps=False)],
                  needs(linux="success", macos="success", windows="cancelled", ios="cancelled"),
                  optional=["app-ui-kit (windows-msvc)", "windows"])
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("ios (needed job; no leg of it listed)",
                                   "cancelled (timed out, no runner or cancelled)")])

    def test_needed_job_missing_from_the_list(self):
        v = judge(ALL_GREEN[:2], needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("windows (needed job; no leg of it listed)",
                                   "cancelled (timed out, no runner or cancelled)")])

    def test_needed_job_red_but_list_green_is_red(self):
        v = judge(ALL_GREEN, needs(linux="success", macos="success", windows="failure"))
        self.assertEqual(v.state, "red")

    def test_needed_job_with_no_result_is_missing(self):
        v = judge(None, needs(linux="success", macos=""))
        self.assertEqual(bad(v), [("macos", "missing")])
        self.assertEqual(v.marker, "not verified: 1 missing")

    def test_no_needs_is_missing(self):
        v = judge(ALL_GREEN, {})
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("(no needed job)", "missing")])

    def test_api_unreadable_judges_by_needs(self):
        v = judge(None, GREEN_NEEDS)
        self.assertEqual(v.state, "passed")
        self.assertEqual([r["name"] for r in v.rows], ["linux", "macos", "windows"])
        self.assertEqual(judge(None, needs(linux="success", macos="cancelled")).state, "not-verified")
        self.assertEqual(judge(None, needs(linux="failure", macos="cancelled")).state, "red")

    def test_empty_job_list_judges_by_needs(self):
        v = judge([], needs(linux="success", windows="cancelled"))
        self.assertEqual(v.state, "not-verified")
        self.assertTrue(v.notes)

    def test_optional_leg_is_named_and_excused(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", runner="", steps=False)],
                  needs(linux="success", macos="success", windows="cancelled"),
                  optional=["app-ui-kit (windows-*)", "windows"])
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", OWN))
        self.assertIn("optional, not passed: app-ui-kit (windows-msvc) (did not run (no runner))", v.line)
        self.assertIn("app-ui-kit (windows-msvc)  did not run (no runner) (optional)", "\n".join(v.table()))

    def test_optional_red_leg_is_excused(self):
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")],
                  needs(linux="success", macos="success", windows="failure"),
                  optional=["app-ui-kit (windows-msvc)", "windows"])
        self.assertEqual(v.state, "passed")

    def test_optional_leg_alone_does_not_excuse_its_needed_job(self):
        # OPTIONAL names the leg but not its needed job: the job still decides (a needed job is matched by its id).
        v = judge(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")],
                  needs(linux="success", macos="success", windows="failure"), optional=["app-ui-kit (windows-msvc)"])
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("windows (needed job; no leg of it listed)", "failed")])

    def test_optional_does_not_excuse_another_leg(self):
        v = judge([leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (macos)", "cancelled", took=120),
                   leg("app-ui-kit (windows-msvc)", "cancelled", runner="")],
                  needs(linux="success", macos="cancelled", windows="cancelled"), optional=["app-ui-kit (windows-*)"])
        self.assertEqual(v.title, f"{OWN} (not verified: 1 timed out at 2m)")
        self.assertEqual(len(v.excused), 1)

    def test_optional_matching_nothing_is_noted(self):
        v = judge(ALL_GREEN, needs(linux="success"), optional=["app-ui-kit (freebsd)"])
        self.assertTrue(any("matches no leg" in n for n in v.notes))

    def test_limit(self):
        self.assertEqual(everywhere.limit_seconds("2m"), 120)
        self.assertEqual(everywhere.limit_seconds("90s"), 90)
        self.assertEqual(everywhere.limit_seconds("1h"), 3600)
        with self.assertRaises(ValueError):
            everywhere.limit_seconds("soon")


class Main(unittest.TestCase):
    """main() end to end, with the API planted: exit status, outputs, the per-leg table and the step summary."""

    def run_main(self, legs, need_results, optional="", api_error=False, env_extra=None):
        d = tempfile.mkdtemp()
        summary, output = os.path.join(d, "summary.md"), os.path.join(d, "output")
        env = {"NEEDS": json.dumps(need_results), "OPTIONAL": optional, "GITHUB_STEP_SUMMARY": summary,
               "GITHUB_OUTPUT": output}
        env.update(env_extra or {})
        api = mock.patch.object(everywhere, "legs_from_api",
                                side_effect=OSError("no network") if api_error else None, return_value=legs)
        out = io.StringIO()
        with mock.patch.dict(os.environ, env), api, redirect_stdout(out):
            code = everywhere.main(["everywhere.py", OWN, "2m"])
        md = read(summary) if os.path.exists(summary) else ""
        outputs = {}
        if os.path.exists(output):
            text = read(output)
            for m in re.finditer(r"^(\w+)<<(\S+)\n(.*?)\n\2$", text, re.S | re.M):
                outputs[m.group(1)] = m.group(3)
        return code, out.getvalue(), md, outputs

    def test_green(self):
        code, out, md, o = self.run_main(ALL_GREEN, GREEN_NEEDS)
        self.assertEqual(code, 0)
        self.assertEqual((o["state"], o["marker"]), ("passed", ""))
        self.assertTrue(out.rstrip().endswith(f"{OWN}: every leg passed (3)"))
        self.assertIn("| app-ui-kit (macos) | passed | required |", md)

    def test_pr_1250_is_not_verified_not_passed_not_red(self):
        legs = [leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (linux-clang)", "success"),
                leg("app-ui-kit (macos)", "success"),
                leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0, steps=False),
                leg("app-ui-kit (windows-clang-cl)", "cancelled", runner="", took=0, steps=False)]
        code, out, md, o = self.run_main(legs, needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(code, 0)
        self.assertEqual(o["state"], "not-verified")
        self.assertEqual(o["marker"], "not verified: 2 did not run")
        self.assertIn("### app-ui-kit-everywhere (not verified: 2 did not run)", md)
        self.assertIn("| app-ui-kit (windows-clang-cl) | did not run (no runner) | required |", md)
        self.assertIn("app-ui-kit (windows-msvc): did not run (no runner); not verified, to be run again", out)
        self.assertNotIn("::error", out)
        self.assertNotIn("every leg passed", out)

    def test_red(self):
        code, out, _, o = self.run_main(ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")],
                                        needs(linux="success", macos="success", windows="failure"))
        self.assertEqual((code, o["state"]), (1, "red"))
        self.assertIn("::error title=app-ui-kit-everywhere::app-ui-kit (windows-msvc) failed", out)

    def test_api_down_still_names_not_verified(self):
        code, out, _, o = self.run_main(None, needs(linux="success", windows="cancelled"), api_error=True)
        self.assertEqual((code, o["state"]), (0, "not-verified"))
        self.assertIn("could not list this run's legs", out)

    def test_needs_missing_is_red(self):
        out = io.StringIO()
        d = tempfile.mkdtemp()
        with mock.patch.dict(os.environ, {"GITHUB_OUTPUT": os.path.join(d, "o")}, clear=True), redirect_stdout(out):
            self.assertEqual(everywhere.main(["everywhere.py", OWN, "2m"]), 1)
        self.assertIn("NEEDS", out.getvalue())
        self.assertIn("state<<", read(os.path.join(d, "o")))

    def test_needs_malformed_is_red(self):
        code, out, _, o = self.run_main(ALL_GREEN, {}, env_extra={"NEEDS": "[1, 2]"})
        self.assertEqual((code, o["state"]), (1, "red"))

    def test_optional_named_in_summary(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=120)]
        code, out, md, o = self.run_main(legs, needs(linux="success", macos="success", windows="cancelled"),
                                         optional="app-ui-kit (windows-msvc),windows")
        self.assertEqual((code, o["state"], o["marker"]), (0, "passed", ""))
        self.assertIn("(optional, so it does not decide", out)
        self.assertIn("| app-ui-kit (windows-msvc) | timed out (limit 2m) | optional |", md)


PR_EVENTS = ("pull_request", "pull_request_target")
PR_FILTERS = ("paths", "paths-ignore", "branches", "branches-ignore", "types")


def pr_triggers(text):
    """The pull request events a workflow runs on (pull_request, pull_request_target), each with the filters it names,
    in every form `on:` takes: a scalar (on: pull_request), a list (on: [push, pull_request]), or a map whose event is
    empty, {} or an inline map ({branches: [v2]}), or a block of filters."""
    on = re.search(r"^on:[ \t]*(\S.*?)?[ \t]*(?:#.*)?$", text, re.M)
    if on is None:
        return {}
    if on.group(1):
        value = on.group(1).strip()
        names = [n.strip().strip("'\"") for n in value.strip("[]").split(",")] if value.startswith("[") else [value]
        return {n: [] for n in names if n in PR_EVENTS}
    block = re.match(r"((?:[ #].*\n|\n)*)", text[on.end() + 1:]).group(1)
    found = {}
    for m in re.finditer(r"^  (pull_request(?:_target)?):[ \t]*(.*?)[ \t]*(?:#.*)?$", block, re.M):
        inline = m.group(2)
        if inline and inline != "{}":
            found[m.group(1)] = re.findall(r"(?:^|[{,])\s*(" + "|".join(PR_FILTERS) + r")\s*:", inline.strip())
            continue
        sub = re.match(r"((?:    .*\n|\n)*)", block[m.end() + 1:]).group(1)
        found[m.group(1)] = re.findall(r"^    (" + "|".join(PR_FILTERS) + r"):", sub, re.M)
    return found


def workflow_verdicts(text):
    """The verdict checks a workflow gives on a pull request, by the literal name prefix of each verdict job (the job
    that needs only an -legs job; its name is that prefix and then a ${{ }} title), and what is wrong with it: a verdict
    whose -legs job judges under another name; a pull_request trigger filtered by paths, paths-ignore, branches,
    branches-ignore or types (the verdict would be required on pull requests it never runs for, blocking them forever);
    a workflow that runs on every pull request and gives no verdict (a run with no jobs yet would read as green)."""
    triggers = pr_triggers(text)
    jobs_at = re.search(r"^jobs:\n", text, re.M)
    jobs = {}
    if jobs_at:
        parts = re.split(r"^  ([A-Za-z0-9_-]+):[ \t]*\n", text[jobs_at.end():], flags=re.M)
        jobs = dict(zip(parts[1::2], parts[2::2]))
    verdicts, problems = [], []
    for job_id, body in jobs.items():
        needs = re.search(r"^    needs: \[([A-Za-z0-9_-]+-everywhere-legs)\]$", body, re.M)
        if needs is None:
            continue
        name = re.search(r"^    name: (?:>-\n\s+)?(.*)$", body, re.M)
        prefix = name.group(1).split("${{")[0].strip() if name else ""
        legs = jobs.get(needs.group(1), "")
        judged = re.search(r"everywhere\.py (\S+) ", legs)
        if not prefix.endswith("-everywhere"):
            problems.append(f"verdict job {job_id} is named {prefix!r}, not an -everywhere check")
        if judged is None or judged.group(1) != prefix:
            problems.append(f"verdict job {job_id} is named {prefix!r} but {needs.group(1)} judges "
                            f"{judged.group(1) if judged else 'nothing'!r}")
        verdicts.append(prefix)
    for event, filters in triggers.items():
        if verdicts and filters:
            problems.append(f"{event} is filtered by {', '.join(filters)}: its verdict would block every pull "
                            "request it does not run for")
    if jobs and not verdicts and any(not f for f in triggers.values()):
        problems.append("runs on every pull request but gives no -everywhere verdict")
    if verdicts and not triggers:
        problems.append("has a verdict but does not run on pull requests")
    return verdicts, problems


def forge_verdicts(root):
    body = re.search(r"nexus_v2_verdict_checks\(\) \{(.*?)\n\}",
                     read(os.path.join(root, "app", "edges", "forge.cpp")), re.S)
    return re.findall(r'"([^"]+)"', body.group(1)) if body else None


PLANTED_EDGES = """name: app-edges
on:
  push:
    branches: [v2, main]
  pull_request:
  workflow_dispatch:
jobs:
  linux:
    name: app-edges (linux)
    runs-on: [self-hosted]
  app-edges-everywhere-legs:
    name: app-edges-everywhere-legs
    needs: [linux]
    steps:
      - run: python3 -I .github/everywhere.py app-edges-everywhere 2m
  app-edges-everywhere:
    name: >-
      app-edges-everywhere${{ needs.app-edges-everywhere-legs.outputs.marker }}
    needs: [app-edges-everywhere-legs]
"""


class VerdictNames(unittest.TestCase):
    """app/edges' merge_pr requires each workflow's verdict check by name (nexus_v2_verdict_checks in
    app/edges/forge.cpp). The list must be exactly the verdict jobs' own names, every workflow that runs on every pull
    request must give one, and none may be filtered to some pull requests."""

    def test_planted_workflow_is_read(self):
        self.assertEqual(workflow_verdicts(PLANTED_EDGES), (["app-edges-everywhere"], []))

    def test_renamed_verdict_job_is_red(self):
        v, problems = workflow_verdicts(PLANTED_EDGES.replace(
            "      app-edges-everywhere${{", "      app-edges-verdict${{"))
        self.assertEqual(v, ["app-edges-verdict"])
        self.assertTrue(problems)
        self.assertNotEqual(sorted(v), ["app-edges-everywhere"])

    def test_filtered_pull_request_is_red(self):
        for planted in ("  pull_request:\n    paths:\n      - app/**\n",
                        "  pull_request:\n    paths-ignore:\n      - docs/**\n",
                        "  pull_request:\n    branches: [v2]\n",
                        "  pull_request:\n    types: [closed]\n"):
            _, problems = workflow_verdicts(PLANTED_EDGES.replace("  pull_request:\n", planted))
            self.assertTrue(any("filtered" in p for p in problems), planted)

    def test_every_trigger_form_is_read(self):
        head = PLANTED_EDGES[:PLANTED_EDGES.index("jobs:\n")]
        forms = {
            "on: pull_request\n": {"pull_request": []},
            "on: [push, pull_request]\n": {"pull_request": []},
            "on: [push, pull_request_target]  # comment\n": {"pull_request_target": []},
            "on:\n  pull_request_target:\n  push:\n": {"pull_request_target": []},
            "on:\n  pull_request: {}\n": {"pull_request": []},
            "on:\n  pull_request: {branches: [v2]}\n": {"pull_request": ["branches"]},
            "on:\n  pull_request_target:\n    paths:\n      - app/**\n": {"pull_request_target": ["paths"]},
            "on: [push]\n": {},
        }
        for on, want in forms.items():
            self.assertEqual(pr_triggers(PLANTED_EDGES.replace(head, "name: x\n" + on)), want, on)

    def test_every_trigger_form_without_verdict_is_red(self):
        cut = PLANTED_EDGES[:PLANTED_EDGES.index("  app-edges-everywhere-legs:")]
        head = cut[:cut.index("jobs:\n")]
        for on in ("on: pull_request\n", "on: [push, pull_request]\n", "on: [pull_request_target]\n",
                   "on:\n  pull_request_target:\n"):
            _, problems = workflow_verdicts(cut.replace(head, "name: x\n" + on))
            self.assertTrue(any("no -everywhere verdict" in p for p in problems), on)

    def test_every_trigger_form_with_verdict_is_read(self):
        head = PLANTED_EDGES[:PLANTED_EDGES.index("jobs:\n")]
        for on in ("on: pull_request\n", "on: [push, pull_request]\n", "on:\n  pull_request_target:\n"):
            self.assertEqual(workflow_verdicts(PLANTED_EDGES.replace(head, "name: x\n" + on)),
                             (["app-edges-everywhere"], []), on)

    def test_filtered_pull_request_target_is_red(self):
        head = PLANTED_EDGES[:PLANTED_EDGES.index("jobs:\n")]
        for on in ("on:\n  pull_request_target:\n    branches: [v2]\n",
                   "on:\n  pull_request: {paths: [app/**]}\n"):
            _, problems = workflow_verdicts(PLANTED_EDGES.replace(head, "name: x\n" + on))
            self.assertTrue(any("filtered" in p for p in problems), on)

    def test_pull_request_workflow_without_verdict_is_red(self):
        cut = PLANTED_EDGES[:PLANTED_EDGES.index("  app-edges-everywhere-legs:")]
        _, problems = workflow_verdicts(cut)
        self.assertTrue(any("no -everywhere verdict" in p for p in problems))

    def test_forge_list_matches_workflows(self):
        root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        if not os.path.exists(os.path.join(root, "app", "edges", "forge.cpp")):
            self.skipTest("no app/edges on this branch")
        listed = forge_verdicts(root)
        self.assertIsNotNone(listed, "nexus_v2_verdict_checks not found in app/edges/forge.cpp")
        wf_dir = os.path.join(root, ".github", "workflows")
        wanted, problems = [], []
        for f in sorted(os.listdir(wf_dir)):
            if f.endswith((".yml", ".yaml")):
                v, p = workflow_verdicts(read(os.path.join(wf_dir, f)))
                wanted += v
                problems += [f"{f}: {x}" for x in p]
        self.assertEqual(problems, [])
        self.assertTrue(wanted)
        self.assertEqual(sorted(listed), sorted(wanted))
        self.assertEqual(len(listed), len(set(listed)))

if __name__ == "__main__":
    unittest.main(verbosity=2)
