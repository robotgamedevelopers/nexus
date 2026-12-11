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


def judge(legs, need_results, optional=(), unchanged=""):
    return everywhere.judge(OWN, "2m", need_results, legs, list(optional), unchanged)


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

    # The change-detect gate (.github/changes.py): a workflow whose layers the change does not touch skips its legs.
    UNCHANGED = "app/ui_kit and what it needs are unchanged"
    GATED = [leg("app-ui-kit (changes)", "success"), leg("app-ui-kit (linux-gcc)", "skipped", runner="", steps=False),
             leg("app-ui-kit (windows-msvc)", "skipped", runner="", steps=False)]

    def test_unchanged_layer_skipped_legs_pass(self):
        v = judge(self.GATED, needs(changes="success", linux="skipped", windows="skipped"), unchanged=self.UNCHANGED)
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", OWN))
        self.assertEqual(v.line, f"{OWN}: every leg passed (3), 2 not needed by this change")
        self.assertIn(("app-ui-kit (linux-gcc)", f"not needed ({self.UNCHANGED})"),
                      [(r["name"], r["label"]) for r in v.rows])

    def test_skipped_legs_without_the_gate_stay_not_verified(self):
        v = judge(self.GATED, needs(changes="success", linux="skipped", windows="skipped"))
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: 2 did not run"))

    def test_unchanged_never_excuses_a_leg_that_ran(self):
        legs = self.GATED[:1] + [leg("app-ui-kit (linux-gcc)", "failure"),
                                 leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0, steps=False)]
        v = judge(legs, needs(changes="success", linux="failure", windows="cancelled"), unchanged=self.UNCHANGED)
        self.assertEqual(v.state, "red")
        self.assertIn(("app-ui-kit (windows-msvc)", "did not run (no runner)"), bad(v))

    def test_unchanged_by_needs_alone(self):
        v = judge(None, needs(changes="success", linux="skipped", windows="skipped"), unchanged=self.UNCHANGED)
        self.assertEqual((v.state, v.marker), ("passed", ""))

    def test_failed_gate_is_red_and_its_skips_not_verified(self):
        legs = [leg("app-ui-kit (changes)", "failure")] + self.GATED[1:]
        v = judge(legs, needs(changes="failure", linux="skipped", windows="skipped"))
        self.assertEqual(v.state, "red")
        self.assertEqual(len(v.unverified), 2)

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

    def test_unchanged_from_the_environment(self):
        legs = [leg("app-ui-kit (changes)", "success"), leg("app-ui-kit (macos)", "skipped", runner="", steps=False)]
        code, out, md, o = self.run_main(legs, needs(changes="success", macos="skipped"),
                                         env_extra={"UNCHANGED": "nothing it builds changed"})
        self.assertEqual((code, o["state"], o["marker"]), (0, "passed", ""))
        self.assertIn("| app-ui-kit (macos) | not needed (nothing it builds changed) | required |", md)
        self.assertNotIn("::warning", out)

    def test_optional_named_in_summary(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=120)]
        code, out, md, o = self.run_main(legs, needs(linux="success", macos="success", windows="cancelled"),
                                         optional="app-ui-kit (windows-msvc),windows")
        self.assertEqual((code, o["state"], o["marker"]), (0, "passed", ""))
        self.assertIn("(optional, so it does not decide", out)
        self.assertIn("| app-ui-kit (windows-msvc) | timed out (limit 2m) | optional |", md)


if __name__ == "__main__":
    unittest.main(verbosity=2)
