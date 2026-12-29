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
from datetime import datetime, timedelta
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

    # Job of nexus#2148's run, v2-unified (linux-gcc) on amd-1-1: the fleet's 2-minute watchdog stopped it, GitHub
    # concluded it cancelled at the limit, and the fleet's job-completed hook failed its "Complete runner" step. Every
    # step of the code passed or was cancelled; the verdict read it as failed (step "Complete runner") and went red.
    JOB_CUT_BY_FLEET = {
        "name": "v2-unified (linux-gcc)", "status": "completed", "conclusion": "cancelled", "runner_name": "amd-1-1",
        "started_at": "2026-12-22T06:33:10Z", "completed_at": "2026-12-22T06:35:11Z",
        "steps": [
            {"name": "Set up job", "number": 1, "conclusion": "success"},
            {"name": "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 2,
             "conclusion": "success"},
            {"name": "Build", "number": 3, "conclusion": "success"},
            {"name": "Tests", "number": 4, "conclusion": "cancelled"},
            {"name": "Complete runner", "number": 8, "conclusion": "failure"},
            {"name": "Complete job", "number": 9, "conclusion": "success"},
        ],
    }
    V2U_GREEN = [leg("v2-unified (linux-clang)", "success"), leg("v2-unified (macos-arm64)", "success")]

    def test_cut_by_the_fleet_hook_is_timed_out_not_red(self):
        v = everywhere.judge("v2-unified-everywhere", "2m", needs(linux="cancelled", macos="success"),
                             self.V2U_GREEN + [self.JOB_CUT_BY_FLEET], [])
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("v2-unified (linux-gcc)", "timed out (limit 2m)")])
        self.assertEqual(v.title, "v2-unified-everywhere (not verified: 1 timed out at 2m)")
        self.assertNotIn("Complete runner", v.line)
        self.assertNotIn("failed", v.line)

    def test_fleet_hook_red_on_an_early_cancel_is_cancelled(self):
        job = dict(self.JOB_CUT_BY_FLEET, completed_at="2026-12-22T06:33:50Z")
        v = everywhere.judge("v2-unified-everywhere", "2m", needs(linux="cancelled", macos="success"),
                             self.V2U_GREEN + [job], [])
        self.assertEqual(bad(v), [("v2-unified (linux-gcc)", "cancelled (after 40s)")])
        self.assertEqual(v.state, "not-verified")

    def test_a_code_step_red_before_the_fleet_hook_is_still_red(self):
        steps = [dict(st, conclusion="failure") if st["name"] == "Build" else st for st in self.JOB_CUT_BY_FLEET["steps"]]
        v = everywhere.judge("v2-unified-everywhere", "2m", needs(linux="cancelled", macos="success"),
                             self.V2U_GREEN + [dict(self.JOB_CUT_BY_FLEET, steps=steps)], [])
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("v2-unified (linux-gcc)", 'failed (step "Build"; then cancelled at the limit)')])

    # Job 157453827781, ci `linux` on PR #2155's own run (amd-2-1, 125 s): the tier_pr tests cut by the fleet's watchdog.
    JOB_157453827781 = {
        "name": "linux", "status": "completed", "conclusion": "cancelled",
        "runner_name": "amd-2-1",
        "started_at": "2026-12-22T07:34:13Z", "completed_at": "2026-12-22T07:36:18Z",
        "steps": [
            {"name": "Set up job", "number": 1, "conclusion": "success"},
            {"name": "Set up runner", "number": 2, "conclusion": "success"},
            {"name": "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 3, "conclusion": "success"},
            {"name": "The machine's packages", "number": 4, "conclusion": "success"},
            {"name": "Build directory and caches", "number": 5, "conclusion": "success"},
            {"name": "Configure with the defaults, started", "number": 6, "conclusion": "success"},
            {"name": "Configure and build", "number": 7, "conclusion": "success"},
            {"name": "Only the decided system libraries", "number": 8, "conclusion": "success"},
            {"name": "Configure with the defaults", "number": 9, "conclusion": "success"},
            {"name": "ssh localhost, through this job's own sshd", "number": 10, "conclusion": "success"},
            {"name": "The tier_pr tests", "number": 11, "conclusion": "cancelled"},
            {"name": "Stop this job's sshd", "number": 12, "conclusion": "success"},
            {"name": "Post Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 23, "conclusion": "failure"},
            {"name": "Complete runner", "number": 24, "conclusion": "failure"},
            {"name": "Complete job", "number": 25, "conclusion": "success"},
        ],
    }
    # Job 157449812124, app-drivers (windows-msvc) on captain: the build cut at the limit.
    JOB_157449812124 = {
        "name": "app-drivers (windows-msvc)", "status": "completed", "conclusion": "cancelled",
        "runner_name": "captain-win-robotgamedevelopers-nexus-2",
        "started_at": "2026-12-22T07:40:53Z", "completed_at": "2026-12-22T07:42:59Z",
        "steps": [
            {"name": "Set up job", "number": 1, "conclusion": "success"},
            {"name": "Set up runner", "number": 2, "conclusion": "success"},
            {"name": "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 3, "conclusion": "success"},
            {"name": "Build app/drivers (windows-msvc)", "number": 4, "conclusion": "cancelled"},
            {"name": "app/drivers tests", "number": 5, "conclusion": "skipped"},
            {"name": "Post Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 9, "conclusion": "failure"},
            {"name": "Complete runner", "number": 10, "conclusion": "failure"},
            {"name": "Complete job", "number": 11, "conclusion": "success"},
        ],
    }
    # Job 157443830318, app-drivers (windows-clang-cl) on captain: the build cut at the limit.
    JOB_157443830318 = {
        "name": "app-drivers (windows-clang-cl)", "status": "completed", "conclusion": "cancelled",
        "runner_name": "captain-win-robotgamedevelopers-nexus-2",
        "started_at": "2026-12-22T07:33:06Z", "completed_at": "2026-12-22T07:35:14Z",
        "steps": [
            {"name": "Set up job", "number": 1, "conclusion": "success"},
            {"name": "Set up runner", "number": 2, "conclusion": "success"},
            {"name": "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 3, "conclusion": "success"},
            {"name": "Build app/drivers (windows-clang-cl)", "number": 4, "conclusion": "cancelled"},
            {"name": "app/drivers tests", "number": 5, "conclusion": "skipped"},
            {"name": "Post Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262", "number": 9, "conclusion": "failure"},
            {"name": "Complete runner", "number": 10, "conclusion": "failure"},
            {"name": "Complete job", "number": 11, "conclusion": "success"},
        ],
    }

    def test_post_steps_red_after_the_cut_are_timed_out_not_red(self):
        # The main step cancelled, then "Post Run actions/checkout" and "Complete runner" red as the job was stopped:
        # the scan for a red step ends at the cancelled step, so each is timed out at the limit, never red.
        for job in (self.JOB_157453827781, self.JOB_157449812124, self.JOB_157443830318):
            with self.subTest(job=job["name"]):
                v = everywhere.judge(OWN, "2m", needs(linux="cancelled"), [job], [])
                self.assertEqual(v.state, "not-verified")
                self.assertEqual(bad(v), [(job["name"], "timed out (limit 2m)")])
                self.assertEqual(v.title, f"{OWN} (not verified: 1 timed out at 2m)")
                self.assertNotIn("Post Run", v.line)
                self.assertIsNone(everywhere.red_step(job))

    def test_a_red_step_before_the_cancel_is_still_red_with_red_post_steps(self):
        # The same record with its build step red before the cancel: red, named by that step.
        steps = [dict(st, conclusion="failure") if st["name"] == "Configure and build" else st
                 for st in self.JOB_157453827781["steps"]]
        v = everywhere.judge(OWN, "2m", needs(linux="cancelled"), [dict(self.JOB_157453827781, steps=steps)], [])
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("linux", 'failed (step "Configure and build"; then cancelled at the limit)')])
        # The older red fixtures read red as before: a real red step before any cancelled step.
        self.assertEqual(everywhere.red_step(self.JOB_149575075440), "Core's tests")

    def test_limit(self):
        self.assertEqual(everywhere.limit_seconds("2m"), 120)
        self.assertEqual(everywhere.limit_seconds("90s"), 90)
        self.assertEqual(everywhere.limit_seconds("1h"), 3600)
        with self.assertRaises(ValueError):
            everywhere.limit_seconds("soon")


# app-store.yml on a pull request: its macOS and Windows legs run on push to v2 and on dispatch only (PUSH_ONLY). A
# matrix job skipped by its `if:` is one job, its name's matrix expression not filled in.
STORE = "app-store-everywhere"
STORE_PUSH_ONLY = ["app-store (macos)", "apple", "app-store (windows-*)", "windows"]
STORE_LINUX = [leg("app-store (linux-gcc)", "success"), leg("app-store (linux-clang)", "success")]
STORE_SKIPPED = [leg("app-store (macos)", "skipped", runner=None, took=0, steps=False),
                 leg("app-store (windows-${{ matrix.compiler }})", "skipped", runner=None, took=0, steps=False)]
STORE_SKIPPED_NEEDS = needs(linux="success", apple="skipped", windows="skipped")


def store(legs, need_results, event, push_only=STORE_PUSH_ONLY, optional=()):
    return everywhere.judge(STORE, "2m", need_results, legs, list(optional), push_only, event)


class PushOnly(unittest.TestCase):
    """PUSH_ONLY: legs that skip pull requests are named, not judged, on a pull request; required on push."""

    def test_pull_request_skips_are_named_and_the_check_passes(self):
        v = store(STORE_LINUX + STORE_SKIPPED, STORE_SKIPPED_NEEDS, "pull_request")
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", STORE))
        self.assertEqual(v.line, f"{STORE}: every leg that ran passed (2); not run on a pull request, by design (they run "
                                 "on push to v2 and on manual dispatch): app-store (macos), "
                                 "app-store (windows-*)")
        self.assertEqual(v.excused, [])
        self.assertNotIn("needed job", " ".join(r["name"] for r in v.rows))
        self.assertEqual(v.notes, [])

    def test_pull_request_red_of_a_leg_that_ran_is_red(self):
        # The Linux legs are not PUSH_ONLY: their red is red beside the excused skips.
        v = store([STORE_LINUX[0], leg("app-store (linux-clang)", "failure")] + STORE_SKIPPED,
                  needs(linux="failure", apple="skipped", windows="skipped"), "pull_request")
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("app-store (linux-clang)", "failed")])

    def test_pull_request_push_only_leg_that_ran_red_is_red(self):
        # Should a PUSH_ONLY leg run on a pull request after all, it is judged: PUSH_ONLY excuses only a skip.
        v = store(STORE_LINUX + [leg("app-store (macos)", "failure"), STORE_SKIPPED[1]],
                  needs(linux="success", apple="failure", windows="skipped"), "pull_request")
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("app-store (macos)", "failed")])

    def test_pull_request_push_only_leg_that_did_not_finish_is_not_verified(self):
        v = store(STORE_LINUX + [leg("app-store (macos)", "cancelled", runner="", steps=False), STORE_SKIPPED[1]],
                  needs(linux="success", apple="cancelled", windows="skipped"), "pull_request")
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-store (macos)", "did not run (no runner)")])

    def test_pull_request_skip_of_a_leg_not_push_only_is_not_verified(self):
        v = store([STORE_LINUX[0], leg("app-store (linux-clang)", "skipped")] + STORE_SKIPPED,
                  needs(linux="skipped", apple="skipped", windows="skipped"), "pull_request")
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-store (linux-clang)", "did not run (skipped)")])

    def test_push_and_dispatch_require_them_again(self):
        for event in ("push", "workflow_dispatch"):
            v = store(STORE_LINUX + STORE_SKIPPED, STORE_SKIPPED_NEEDS, event)
            self.assertEqual(v.state, "not-verified", event)
            self.assertEqual(v.marker, "not verified: 2 did not run", event)
            self.assertEqual(v.not_on_pr, [], event)

    def test_push_all_green(self):
        legs = STORE_LINUX + [leg("app-store (macos)", "success"), leg("app-store (windows-msvc)", "success"),
                              leg("app-store (windows-clang-cl)", "success")]
        v = store(legs, needs(linux="success", apple="success", windows="success"), "push")
        self.assertEqual(v.line, f"{STORE}: every leg passed (5)")

    def test_push_red_is_red(self):
        legs = STORE_LINUX + [leg("app-store (macos)", "success"), leg("app-store (windows-msvc)", "failure"),
                              leg("app-store (windows-clang-cl)", "success")]
        v = store(legs, needs(linux="success", apple="success", windows="failure"), "push")
        self.assertEqual(v.state, "red")

    def test_push_superseded_leg_is_not_verified_never_red(self):
        # A newer v2 push cancels this head's queued Windows legs (their job-level concurrency group) and its running
        # macOS leg: not verified, never red.
        legs = STORE_LINUX + [leg("app-store (macos)", "cancelled", took=50),
                              leg("app-store (windows-msvc)", "cancelled", runner=None, took=0, steps=False),
                              leg("app-store (windows-clang-cl)", "cancelled", runner=None, took=0, steps=False)]
        v = store(legs, needs(linux="success", apple="cancelled", windows="cancelled"), "push")
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("app-store (macos)", "cancelled (after 50s)"),
                                  ("app-store (windows-clang-cl)", "did not run (no runner, or superseded by a newer push)"),
                                  ("app-store (windows-msvc)", "did not run (no runner, or superseded by a newer push)")])
        self.assertEqual(v.title, f"{STORE} (not verified: 2 did not run, 1 cancelled)")

    def test_pull_request_api_down_judges_by_needs(self):
        v = store(None, STORE_SKIPPED_NEEDS, "pull_request")
        self.assertEqual(v.state, "passed")
        self.assertEqual([r["name"] for r in v.not_on_pr], ["apple", "windows"])

    def test_push_only_without_its_job_id_still_waits_for_the_job(self):
        # The leg is named but its needed job is not: the job's skip is not excused.
        v = store(STORE_LINUX + STORE_SKIPPED, STORE_SKIPPED_NEEDS, "pull_request",
                  push_only=["app-store (macos)", "app-store (windows-*)"])
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(sorted(r["name"] for r in v.unverified),
                         ["apple (needed job; no leg of it listed)", "windows (needed job; no leg of it listed)"])

    def test_every_leg_push_only_and_skipped_is_not_passed(self):
        # Nothing ran: never "passed" with "every leg that ran passed (0)".
        v = store(STORE_SKIPPED, needs(apple="skipped", windows="skipped"), "pull_request")
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(v.marker, "not verified: no required leg passed")
        self.assertEqual(v.title, f"{STORE} (not verified: no required leg passed)")
        self.assertRegex(v.title, MARKER_RE)
        self.assertNotIn("passed (0)", v.line)
        self.assertIn("nothing was checked", v.line)

    def test_every_leg_optional_is_not_passed(self):
        v = judge([leg("app-ui-kit (macos)", "failure")], needs(macos="failure"), optional=["app-ui-kit (macos)", "macos"])
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: no required leg passed"))

    def test_push_superseded_line_says_rerun_only_the_newest_head(self):
        legs = STORE_LINUX + [leg("app-store (macos)", "cancelled", took=50),
                              leg("app-store (windows-msvc)", "cancelled", runner=None, took=0, steps=False),
                              leg("app-store (windows-clang-cl)", "timed_out")]
        v = store(legs, needs(linux="success", apple="cancelled", windows="cancelled"), "push")
        self.assertIn("superseded by a newer push to v2 (or no runner); re-run only the newest v2 head: "
                      "app-store (macos) (cancelled (after 50s)), app-store (windows-msvc)", v.line)
        # A timeout is no supersession: that leg is to be run again.
        self.assertIn("to be run again: app-store (windows-clang-cl) (timed out (limit 2m))", v.line)

    def test_pull_request_api_down_notes_no_push_only_pattern(self):
        v = store(None, STORE_SKIPPED_NEEDS, "pull_request")
        self.assertFalse(any("PUSH_ONLY" in n for n in v.notes))

    def test_push_only_matching_nothing_is_noted(self):
        v = store(STORE_LINUX + STORE_SKIPPED, STORE_SKIPPED_NEEDS, "pull_request",
                  push_only=STORE_PUSH_ONLY + ["app-store (freebsd)"])
        self.assertTrue(any("PUSH_ONLY names 'app-store (freebsd)'" in n for n in v.notes))


class AreaPaths(unittest.TestCase):
    """AREA_RUN=false: a pull request that changes no path of the area skips its legs, and the verdict says so."""
    SKIPPED = [leg("app-store (linux-gcc)", "skipped", runner=None, took=0, steps=False),
               leg("app-store (linux-clang)", "skipped", runner=None, took=0, steps=False)] + STORE_SKIPPED
    NEEDS = needs(**{"app-store-everywhere-paths": "success", "linux": "skipped", "apple": "skipped",
                     "windows": "skipped"})
    WHY = "none of the 2 changed files is a path app-store builds from (.github/areas.txt): app/engine/a.cpp, docs/x.md"

    def judge(self, legs, need_results, event="pull_request", area_run="false"):
        return everywhere.judge(STORE, "2m", need_results, legs, [], STORE_PUSH_ONLY, event, area_run=area_run,
                               area_why=self.WHY)

    def test_untouched_area_passes_and_says_why(self):
        v = self.judge(self.SKIPPED, self.NEEDS)
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", STORE))
        self.assertTrue(v.line.startswith(f"{STORE}: no leg needed on this pull request; not run on this pull request, "
                                          "as it changes no path the area builds from (none of the 2 changed files"))
        self.assertEqual(len(v.not_needed), 4)
        self.assertNotIn("needed job", " ".join(r["name"] for r in v.rows))

    def test_a_leg_that_ran_red_is_still_red(self):
        legs = [leg("app-store (linux-gcc)", "failure")] + self.SKIPPED[1:]
        v = self.judge(legs, dict(self.NEEDS, linux={"result": "failure", "outputs": {}}))
        self.assertEqual(v.state, "red")

    def test_area_run_true_is_as_before(self):
        v = self.judge(self.SKIPPED, self.NEEDS, area_run="true")
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(v.not_needed, [])

    def test_push_ignores_area_run(self):
        v = self.judge(self.SKIPPED, self.NEEDS, event="push")
        self.assertEqual(v.state, "not-verified")

    def test_paths_job_failed_is_red(self):
        # The paths job failed: its needed result is failure, so the verdict is red, never a quiet pass.
        v = self.judge(self.SKIPPED, dict(self.NEEDS, **{"app-store-everywhere-paths": {"result": "failure",
                                                                                         "outputs": {}}}))
        self.assertEqual(v.state, "red")

    def test_main_prints_the_why(self):
        d = tempfile.mkdtemp()
        env = {"NEEDS": json.dumps(self.NEEDS), "GITHUB_STEP_SUMMARY": os.path.join(d, "s"),
               "GITHUB_OUTPUT": os.path.join(d, "o"), "GITHUB_EVENT_NAME": "pull_request", "AREA_RUN": "false",
               "AREA_WHY": self.WHY, "PUSH_ONLY": ",".join(STORE_PUSH_ONLY), "OPTIONAL": ""}
        out = io.StringIO()
        with mock.patch.dict(os.environ, env), mock.patch.object(everywhere, "legs_from_api",
                                                                return_value=self.SKIPPED), redirect_stdout(out):
            code = everywhere.main(["everywhere.py", STORE, "2m"])
        self.assertEqual(code, 0)
        self.assertIn("::notice title=app-store-everywhere::not run on this pull request", out.getvalue())
        self.assertIn("| app-store (linux-gcc) | not run: this pull request changes no path the area builds from | "
                      "not needed |", read(os.path.join(d, "s")))
        self.assertNotIn("::warning", out.getvalue())
# core.yml on a pull request: its macOS and Windows legs run once the pull request is ready for review (READY_ONLY). A
# draft's run skips them: the two matrix jobs, each one job named by its unfilled template. The macOS one's template is
# also the Linux matrix's, so its item names it ("core ($*)=core (macos and ios)").
CORE = "core-everywhere"
CORE_READY_ONLY = ["core ($*)=core (macos and ios)", "core (windows-*)", "apple", "windows"]
CORE_LINUX = [leg(f"core ({t})", "success") for t in ("linux-gcc", "linux-clang", "linux-arm64-gcc", "linux-arm64-clang",
                                                      "freebsd", "android")]
CORE_DRAFT_SKIPPED = [leg("core (${{ matrix.target }})", "skipped", runner=None, took=0, steps=False),
                      leg("core (windows-${{ matrix.compiler }})", "skipped", runner=None, took=0, steps=False)]
CORE_DRAFT_NEEDS = needs(build="success", apple="skipped", windows="skipped")
CORE_READY_LEGS = [leg("core (macos)", "success", runner="mini-m5-1"), leg("core (ios)", "success", runner="mini-m5-2"),
                   leg("core (windows-msvc)", "success", runner="captain-win-robotgamedevelopers-nexus-1"),
                   leg("core (windows-clang-cl)", "success", runner="captain-win-robotgamedevelopers-nexus-2")]
CORE_READY_NEEDS = needs(build="success", apple="success", windows="success")
DRAFT_NAMES = ["core (macos and ios)", "core (windows-*)"]


def core(legs, need_results, draft, event="pull_request", ready_only=CORE_READY_ONLY, optional=(), push_only=()):
    return everywhere.judge(CORE, "2m", need_results, legs, list(optional), list(push_only), event, ready_only, draft)


class Draft(unittest.TestCase):
    """READY_ONLY: the macOS and Windows legs a draft pull request skips leave the check not verified, marker "draft":
    never passed and never red on their account. Ready, pushed or dispatched, each is required like any other."""

    def test_draft_with_linux_green_is_not_verified_draft(self):
        v = core(CORE_LINUX + CORE_DRAFT_SKIPPED, CORE_DRAFT_NEEDS, draft=True)
        self.assertEqual((v.state, v.marker, v.title), ("not-verified", "not verified: draft",
                                                        f"{CORE} (not verified: draft)"))
        self.assertRegex(v.title, MARKER_RE)
        self.assertEqual((v.red, v.unverified), ([], []))
        self.assertEqual([(r["name"], r["label"]) for r in v.draft],
                         [(n, "not run on a draft (runs when ready for review)") for n in DRAFT_NAMES])
        self.assertEqual(v.line, f"{CORE}: not verified: draft; every leg that ran finished green (6); not run on a "
                                 "draft pull request, by design (they run when it is marked ready for review, and on "
                                 "each push while it is ready; a re-run of this run skips them again): "
                                 "core (macos and ios), core (windows-*)")
        # Never read as passed, never as red, and not "to be run again": a re-run skips them again.
        self.assertNotIn("passed", v.line)
        self.assertNotIn("failed", v.line)
        self.assertNotIn("to be run again", v.line)
        self.assertNotIn("needed job", " ".join(r["name"] for r in v.rows))
        self.assertNotIn("${{", " ".join(r["name"] for r in v.rows))
        self.assertEqual(v.notes, [])

    def test_draft_with_a_linux_leg_red_is_red(self):
        legs = CORE_LINUX[:1] + [leg("core (linux-clang)", "failure")] + CORE_LINUX[2:] + CORE_DRAFT_SKIPPED
        v = core(legs, needs(build="failure", apple="skipped", windows="skipped"), draft=True)
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("core (linux-clang)", "failed")])
        self.assertIn("red: failed: core (linux-clang)", v.line)
        # The draft's skipped legs are still named, as with a red leg beside a timed-out one; nothing says green.
        self.assertEqual([r["name"] for r in v.draft], DRAFT_NAMES)
        self.assertEqual(v.marker, "not verified: draft")
        self.assertNotIn("finished green", v.line)
        self.assertNotIn("passed", v.line)

    def test_ready_with_a_macos_leg_cut_at_the_limit_is_timed_out(self):
        legs = CORE_LINUX + [leg("core (macos)", "cancelled", runner="mini-m5-1", took=120)] + CORE_READY_LEGS[1:]
        v = core(legs, needs(build="success", apple="cancelled", windows="success"), draft=False)
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(bad(v), [("core (macos)", "timed out (limit 2m)")])
        self.assertEqual(v.title, f"{CORE} (not verified: 1 timed out at 2m)")
        self.assertEqual(v.draft, [])
        self.assertNotIn("draft", v.line)
        self.assertIn("to be run again: core (macos) (timed out (limit 2m))", v.line)
        self.assertEqual(v.notes, [])

    def test_ready_all_green_passes(self):
        v = core(CORE_LINUX + CORE_READY_LEGS, CORE_READY_NEEDS, draft=False)
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", CORE))
        self.assertEqual(v.line, f"{CORE}: every leg passed (10)")
        self.assertEqual(v.notes, [])

    def test_draft_with_a_linux_leg_cut_names_both(self):
        legs = CORE_LINUX[:5] + [leg("core (android)", "cancelled", took=120)] + CORE_DRAFT_SKIPPED
        v = core(legs, needs(build="cancelled", apple="skipped", windows="skipped"), draft=True)
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(v.title, f"{CORE} (not verified: draft, 1 timed out at 2m)")
        self.assertRegex(v.title, MARKER_RE)
        self.assertEqual(bad(v), [("core (android)", "timed out (limit 2m)")])
        self.assertIn("to be run again: core (android) (timed out (limit 2m))", v.line)
        self.assertIn("not run on a draft pull request", v.line)

    def test_draft_skip_of_a_leg_not_ready_only_is_not_called_draft(self):
        # Skipped for another reason: a Linux leg READY_ONLY does not name is "did not run (skipped)", to be run again.
        legs = CORE_LINUX[:5] + [leg("core (android)", "skipped", runner=None, took=0, steps=False)] + CORE_DRAFT_SKIPPED
        v = core(legs, needs(build="success", apple="skipped", windows="skipped"), draft=True)
        self.assertEqual(bad(v), [("core (android)", "did not run (skipped)")])
        self.assertEqual(v.marker, "not verified: draft, 1 did not run")
        self.assertEqual([r["name"] for r in v.draft], DRAFT_NAMES)

    def test_draft_skip_of_the_whole_linux_matrix_is_not_hidden_by_the_shared_template(self):
        # core's Linux matrix shares the macOS one's name template. Were it skipped as a whole on a draft, its one
        # job would match "core ($*)" too; its needed job, which READY_ONLY does not name, still shows as skipped.
        legs = [CORE_DRAFT_SKIPPED[0]] + CORE_DRAFT_SKIPPED
        v = core(legs, needs(build="skipped", apple="skipped", windows="skipped"), draft=True)
        self.assertEqual(bad(v), [("build (needed job; no leg of it listed)", "did not run (skipped)")])
        self.assertEqual(v.marker, "not verified: draft, 1 did not run")

    def test_ready_skip_of_a_ready_only_leg_is_did_not_run(self):
        # The same skips on a ready pull request are no draft's: each did not run, and is to be run again.
        v = core(CORE_LINUX + CORE_DRAFT_SKIPPED, CORE_DRAFT_NEEDS, draft=False)
        self.assertEqual(v.state, "not-verified")
        self.assertEqual(v.marker, "not verified: 2 did not run")
        self.assertEqual(bad(v), [("core (*)", "did not run (skipped)"), ("core (windows-*)", "did not run (skipped)")])
        self.assertEqual(v.draft, [])
        self.assertNotIn("draft", v.line)

    def test_push_and_dispatch_require_them(self):
        # DRAFT is never "true" off a pull request; were it, the event alone still requires every leg.
        for event in ("push", "workflow_dispatch"):
            for draft in (False, True):
                v = core(CORE_LINUX + CORE_DRAFT_SKIPPED, CORE_DRAFT_NEEDS, draft=draft, event=event)
                self.assertEqual((v.state, v.marker), ("not-verified", "not verified: 2 did not run"), (event, draft))
                self.assertEqual(v.draft, [], (event, draft))
            v = core(CORE_LINUX + CORE_READY_LEGS, CORE_READY_NEEDS, draft=False, event=event)
            self.assertEqual(v.line, f"{CORE}: every leg passed (10)", event)

    def test_draft_ready_only_leg_that_ran_is_judged(self):
        # READY_ONLY excuses only a skip: a leg that ran on a draft after all is judged, so its red is red.
        legs = CORE_LINUX + [leg("core (macos)", "failure"), leg("core (ios)", "success"), CORE_DRAFT_SKIPPED[1]]
        v = core(legs, needs(build="success", apple="failure", windows="skipped"), draft=True)
        self.assertEqual(v.state, "red")
        self.assertEqual(bad(v), [("core (macos)", "failed")])
        self.assertEqual([r["name"] for r in v.draft], ["core (windows-*)"])

    def test_draft_ready_only_leg_cancelled_is_not_called_draft(self):
        legs = CORE_LINUX + [CORE_DRAFT_SKIPPED[0],
                             leg("core (windows-msvc)", "cancelled", runner=None, took=0, steps=False)]
        v = core(legs, needs(build="success", apple="skipped", windows="cancelled"), draft=True)
        self.assertEqual(bad(v), [("core (windows-msvc)", "did not run (no runner)")])
        self.assertEqual(v.marker, "not verified: draft, 1 did not run")

    def test_draft_api_down_judges_by_needs(self):
        v = core(None, CORE_DRAFT_NEEDS, draft=True)
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: draft"))
        self.assertEqual([r["name"] for r in v.draft], ["apple", "windows"])
        self.assertFalse(any("READY_ONLY" in n for n in v.notes))
        v = core(None, needs(build="failure", apple="skipped", windows="skipped"), draft=True)
        self.assertEqual(v.state, "red")
        v = core(None, CORE_READY_NEEDS, draft=False)
        self.assertEqual(v.state, "passed")

    def test_ready_only_without_its_job_id_still_waits_for_the_job(self):
        v = core(CORE_LINUX + CORE_DRAFT_SKIPPED, CORE_DRAFT_NEEDS, draft=True,
                 ready_only=["core ($*)=core (macos and ios)", "core (windows-*)"])
        self.assertEqual(sorted(r["name"] for r in v.unverified),
                         ["apple (needed job; no leg of it listed)", "windows (needed job; no leg of it listed)"])
        self.assertEqual(v.marker, "not verified: draft, 2 did not run")

    def test_ready_only_matching_nothing_is_noted_on_a_draft_alone(self):
        ready_only = CORE_READY_ONLY + ["core (watchos)"]
        v = core(CORE_LINUX + CORE_DRAFT_SKIPPED, CORE_DRAFT_NEEDS, draft=True, ready_only=ready_only)
        self.assertEqual(v.notes, ["READY_ONLY names 'core (watchos)', which matches no leg of this draft's run"])
        # Ready, the legs run under their filled-in names, which the items for a skip need not match: no note.
        v = core(CORE_LINUX + CORE_READY_LEGS, CORE_READY_NEEDS, draft=False, ready_only=ready_only)
        self.assertEqual(v.notes, [])

    def test_draft_with_nothing_that_ran_is_not_passed(self):
        v = core(CORE_DRAFT_SKIPPED, needs(apple="skipped", windows="skipped"), draft=True)
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: draft, no required leg passed"))
        self.assertRegex(v.title, MARKER_RE)
        self.assertIn("nothing was checked", v.line)
        self.assertNotIn("finished green", v.line)

    def test_draft_beside_push_only_legs(self):
        # app.yml: app (macos) waits for ready, the Windows legs for the push to v2. A draft names both; ready, the
        # check passes with the Windows legs named as not run on a pull request.
        linux = [leg(f"app ({t})", "success") for t in ("linux-gcc", "linux-clang", "freebsd")]
        skipped_mac = leg("app (${{ matrix.target }})", "skipped", runner=None, took=0, steps=False)
        skipped_win = leg("app (windows-${{ matrix.compiler }})", "skipped", runner=None, took=0, steps=False)
        kw = dict(optional=[], push_only_patterns=["app (windows-*)", "windows"], event="pull_request",
                  ready_only_items=["app ($*)=app (macos)", "apple"])
        v = everywhere.judge("app-everywhere", "2m", needs(build="success", apple="skipped", windows="skipped"),
                             linux + [skipped_mac, skipped_win], draft=True, **kw)
        self.assertEqual((v.state, v.title), ("not-verified", "app-everywhere (not verified: draft)"))
        self.assertEqual([r["name"] for r in v.draft], ["app (macos)"])
        self.assertEqual([r["name"] for r in v.not_on_pr], ["app (windows-*)"])
        self.assertIn("every leg that ran finished green (3)", v.line)
        self.assertEqual(v.notes, [])
        v = everywhere.judge("app-everywhere", "2m", needs(build="success", apple="success", windows="skipped"),
                             linux + [leg("app (macos)", "success"), skipped_win], draft=False, **kw)
        self.assertEqual((v.state, v.title), ("passed", "app-everywhere"))
        self.assertIn("every leg that ran passed (4)", v.line)

    def test_draft_of_ci_names_the_called_workflows_macos_job(self):
        # ci.yml: its macOS jobs by id, and tailscale.yml's macOS job as the call names it. The needed job tailscale
        # still ran its Linux job, so its result is success and READY_ONLY does not name it.
        ready_only = ["macos", "macos-link", "python-macos", "go-functional-macos", "tailscale / tailscale-macos*"]
        skipped = [leg(n, "skipped", runner=None, took=0, steps=False)
                   for n in ("macos", "macos-link", "python-macos", "go-functional-macos", "tailscale / tailscale-macos")]
        linux = [leg(n, "success") for n in ("runners", "linux", "tailscale / tailscale-linux (1)")]
        need = needs(runners="success", linux="success", tailscale="success", macos="skipped",
                     **{"macos-link": "skipped", "python-macos": "skipped", "go-functional-macos": "skipped"})
        v = everywhere.judge("ci-everywhere", "2m", need, linux + skipped, [], [], "pull_request", ready_only, True)
        self.assertEqual((v.state, v.title), ("not-verified", "ci-everywhere (not verified: draft)"))
        self.assertEqual(len(v.draft), 5)
        self.assertEqual(v.notes, [])
        ran = [leg(n, "success") for n in ("macos", "macos-link", "python-macos", "go-functional-macos",
                                           "tailscale / tailscale-macos (1)")]
        v = everywhere.judge("ci-everywhere", "2m", needs(**{k: "success" for k in need}), linux + ran, [], [],
                             "pull_request", ready_only, False)
        self.assertEqual(v.line, "ci-everywhere: every leg passed (8)")


class DraftAndAreaPaths(unittest.TestCase):
    """A draft pull request whose area is untouched: every leg, the macOS and Windows ones the draft skips among them,
    was skipped because nothing it builds from changed, so each reads NOT_NEEDED, never DRAFT, and the check passes.
    A draft that touches the area is judged as any draft (the area's paths excuse nothing then)."""
    PATHS = "core-everywhere-paths"
    WHY = "none of the 1 changed files is a path core builds from (.github/areas.txt): app/engine/engine.cpp"
    LINUX_SKIPPED = [leg("core (${{ matrix.target }})", "skipped", runner=None, took=0, steps=False)]

    def judge(self, legs, need_results, area_run, draft=True):
        return everywhere.judge(CORE, "2m", need_results, legs, [], [], "pull_request", CORE_READY_ONLY, draft,
                                area_run=area_run, area_why=self.WHY)

    def test_draft_untouched_area_passes_not_needed_not_draft(self):
        legs = self.LINUX_SKIPPED + CORE_DRAFT_SKIPPED[1:]
        v = self.judge(legs, needs(**{self.PATHS: "success", "build": "skipped", "apple": "skipped",
                                       "windows": "skipped"}), area_run="false")
        self.assertEqual((v.state, v.marker, v.title), ("passed", "", CORE))
        self.assertEqual(v.draft, [])
        self.assertTrue(v.not_needed)
        self.assertEqual({r["kind"] for r in v.rows}, {everywhere.NOT_NEEDED})
        self.assertTrue(v.line.startswith(f"{CORE}: no leg needed on this pull request; not run on this pull request, "
                                          "as it changes no path the area builds from (none of the 1 changed files"))
        self.assertNotIn("draft", v.line)

    def test_draft_touched_area_is_not_verified_draft(self):
        v = self.judge(CORE_LINUX + CORE_DRAFT_SKIPPED,
                       needs(**{self.PATHS: "success", "build": "success", "apple": "skipped", "windows": "skipped"}),
                       area_run="true")
        self.assertEqual((v.state, v.title), ("not-verified", f"{CORE} (not verified: draft)"))
        self.assertEqual([r["name"] for r in v.draft], DRAFT_NAMES)
        self.assertEqual(v.not_needed, [])

    def test_ready_untouched_area_passes(self):
        legs = self.LINUX_SKIPPED + CORE_DRAFT_SKIPPED[1:]
        v = self.judge(legs, needs(**{self.PATHS: "success", "build": "skipped", "apple": "skipped",
                                       "windows": "skipped"}), area_run="false", draft=False)
        self.assertEqual((v.state, v.title), ("passed", CORE))
        self.assertEqual(v.draft, [])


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


    def test_pull_request_push_only_summary(self):
        code, out, md, o = self.run_main(
            [leg("app-ui-kit (linux-gcc)", "success"),
             leg("app-ui-kit (macos)", "skipped", runner=None, took=0, steps=False),
             leg("app-ui-kit (windows-${{ matrix.compiler }})", "skipped", runner=None, took=0, steps=False)],
            needs(linux="success", macos="skipped", windows="skipped"),
            env_extra={"PUSH_ONLY": "app-ui-kit (macos),macos,app-ui-kit (windows-*),windows",
                       "GITHUB_EVENT_NAME": "pull_request"})
        self.assertEqual((code, o["state"], o["marker"]), (0, "passed", ""))
        line = ("Not run on a pull request, by design (they run on push to v2 and on manual dispatch): "
                "app-ui-kit (macos), app-ui-kit (windows-*).")
        self.assertIn(f"### {OWN}\n\n{line}\n", md)
        self.assertIn("| app-ui-kit (macos) | not run on a pull request (runs on push to v2) | on push |", md)
        self.assertIn("| app-ui-kit (windows-*) | not run on a pull request (runs on push to v2) | on push |", md)
        self.assertNotIn("${{", md + out)
        self.assertIn("::notice title=app-ui-kit-everywhere::not run on a pull request", out)
        self.assertNotIn("::warning", out)
        self.assertNotIn("::error", out)

    def test_push_superseded_warning(self):
        code, out, md, o = self.run_main(
            [leg("app-ui-kit (linux-gcc)", "success"),
             leg("app-ui-kit (macos)", "cancelled", runner=None, took=0, steps=False)],
            needs(linux="success", macos="cancelled"),
            env_extra={"PUSH_ONLY": "app-ui-kit (macos),macos", "GITHUB_EVENT_NAME": "push"})
        self.assertEqual((code, o["state"]), (0, "not-verified"))
        self.assertIn("app-ui-kit (macos): did not run (no runner, or superseded by a newer push); superseded by a newer "
                      "push to v2 (or no runner); re-run only the newest v2 head", out)
        self.assertNotIn("::error", out)

    def test_nothing_passed_warns(self):
        code, out, md, o = self.run_main(
            [leg("app-ui-kit (macos)", "skipped", runner=None, took=0, steps=False)], needs(macos="skipped"),
            env_extra={"PUSH_ONLY": "app-ui-kit (macos),macos", "GITHUB_EVENT_NAME": "pull_request"})
        self.assertEqual((code, o["state"], o["marker"]), (0, "not-verified", "not verified: no required leg passed"))
        self.assertIn("no required leg passed: nothing was checked", out)

    DRAFT_ENV = {"READY_ONLY": "app-ui-kit (macos),macos,app-ui-kit (windows-*),windows", "DRAFT": "true",
                 "GITHUB_EVENT_NAME": "pull_request"}
    DRAFT_LEGS = [leg("app-ui-kit (linux-gcc)", "success"),
                  leg("app-ui-kit (macos)", "skipped", runner=None, took=0, steps=False),
                  leg("app-ui-kit (windows-${{ matrix.compiler }})", "skipped", runner=None, took=0, steps=False)]

    def test_draft_summary(self):
        code, out, md, o = self.run_main(self.DRAFT_LEGS, needs(linux="success", macos="skipped", windows="skipped"),
                                         env_extra=self.DRAFT_ENV)
        # Not red (exit 0), not passed: the state and the marker say draft.
        self.assertEqual((code, o["state"], o["marker"]), (0, "not-verified", "not verified: draft"))
        line = ("Not run on a draft pull request, by design (they run when it is marked ready for review, and on each "
                "push while it is ready; a re-run of this run skips them again): app-ui-kit (macos), "
                "app-ui-kit (windows-*).")
        self.assertIn(f"### {OWN} (not verified: draft)\n\n{line}\n", md)
        self.assertIn("| app-ui-kit (macos) | not run on a draft (runs when ready for review) | when ready |", md)
        self.assertIn("| app-ui-kit (windows-*) | not run on a draft (runs when ready for review) | when ready |", md)
        self.assertIn("| app-ui-kit (linux-gcc) | passed | required |", md)
        self.assertIn(f"::notice title={OWN} (not verified: draft)::not run on a draft pull request", out)
        self.assertNotIn("::warning", out)
        self.assertNotIn("::error", out)
        self.assertNotIn("${{", md + out)
        self.assertTrue(o["verdict"].startswith(f"{OWN}: not verified: draft; every leg that ran finished green (1)"))

    def test_draft_red_exits_red(self):
        legs = [leg("app-ui-kit (linux-gcc)", "failure")] + self.DRAFT_LEGS[1:]
        code, out, md, o = self.run_main(legs, needs(linux="failure", macos="skipped", windows="skipped"),
                                         env_extra=self.DRAFT_ENV)
        self.assertEqual((code, o["state"]), (1, "red"))
        self.assertIn(f"::error title={OWN}::app-ui-kit (linux-gcc) failed", out)

    def test_ready_env_requires_the_legs(self):
        # DRAFT "false" (a ready pull request) and DRAFT unset or empty (push, dispatch): the same skips did not run.
        for draft in ("false", "", None):
            env = dict(self.DRAFT_ENV)
            if draft is None:
                del env["DRAFT"]
            else:
                env["DRAFT"] = draft
            with mock.patch.dict(os.environ):
                os.environ.pop("DRAFT", None)
                code, out, md, o = self.run_main(self.DRAFT_LEGS,
                                                 needs(linux="success", macos="skipped", windows="skipped"),
                                                 env_extra=env)
            self.assertEqual((code, o["state"], o["marker"]), (0, "not-verified", "not verified: 2 did not run"), draft)
            self.assertNotIn("draft", md)

    def test_push_requires_push_only_legs(self):
        code, out, md, o = self.run_main(
            [leg("app-ui-kit (linux-gcc)", "success"),
             leg("app-ui-kit (macos)", "skipped", runner=None, took=0, steps=False)],
            needs(linux="success", macos="skipped"),
            env_extra={"PUSH_ONLY": "app-ui-kit (macos),macos", "GITHUB_EVENT_NAME": "push"})
        self.assertEqual((code, o["state"], o["marker"]), (0, "not-verified", "not verified: 1 did not run"))
        self.assertNotIn("not run on a pull request", md)



def step(n, name, conclusion, start, end):
    return {"name": name, "number": n, "status": "completed", "conclusion": conclusion,
            "started_at": f"2026-12-22T{start}Z", "completed_at": f"2026-12-22T{end}Z"}


def job_at(name, conclusion, start, end, steps, runner="mini-m5-1"):
    return {"name": name, "status": "completed", "conclusion": conclusion, "runner_name": runner,
            "started_at": f"2026-12-22T{start}Z", "completed_at": f"2026-12-22T{end}Z", "steps": steps}


CHECKOUT = "Run actions/checkout@11d5960a326750d5838078e36cf38b85af677262"


class SlotWait(unittest.TestCase):
    """Where the 2 minutes are counted. The fleet's job-started hook ("Set up runner") may wait for one of the machine's
    build slots, then arms the fleet's 2-minute watchdog, counted from its end; GitHub counts a job's own
    timeout-minutes from the job's start. So a per-commit job's timeout-minutes is JOB_LIMIT_MINUTES on push and pull
    request (2 on a manual dispatch, which the fleet does not time), and the verdict reads each limit from its own
    start: the watchdog's cut is timed out at 2m, the job's own limit reached while it waited is timed out waiting for
    a build slot, and neither is ever red or passed."""

    # Job 157566947503, cache-warm android on hetzner-1-2, a push to main with timeout-minutes 60: the fleet's
    # watchdog alone stopped it. The step it killed ended red (exit code 137) 120 s after the job-started hook ended,
    # "Complete runner" failed the job ("CI rule: per-commit jobs finish in 2m"), and GitHub concluded it failure,
    # not cancelled. With timeout-minutes above 2 this is what every cut per-commit job looks like.
    FLEET_CUT = job_at("android (hetzner-1-2)", "failure", "10:33:47", "10:35:55", [
        step(1, "Set up job", "success", "10:33:48", "10:33:49"),
        step(2, "Set up runner", "success", "10:33:49", "10:33:50"),
        step(3, CHECKOUT, "success", "10:33:50", "10:33:53"),
        step(4, "The runner this entry names", "success", "10:33:53", "10:33:53"),
        step(5, "Build directory and caches", "success", "10:33:53", "10:33:53"),
        step(6, "The NDK and Rust's Android target", "success", "10:33:53", "10:33:53"),
        step(7, "Configure and build", "failure", "10:33:53", "10:35:50"),
        step(13, f"Post Run {CHECKOUT}", "success", "10:35:50", "10:35:51"),
        step(14, "Complete runner", "failure", "10:35:51", "10:35:51"),
        step(15, "Complete job", "success", "10:35:51", "10:35:51"),
    ], runner="hetzner-1-2")
    # Its annotations, as the checks API gives them.
    FLEET_CUT_NOTES = [
        "Node.js 20 is deprecated. The following actions target Node.js 20 but are being forced to run on Node.js 24: "
        "actions/checkout@11d5960a326750d5838078e36cf38b85af677262.",
        "Process completed with exit code 1.",
        "CI rule: per-commit jobs finish in 2m; move longer work to a nightly (schedule) workflow",
        "Process completed with exit code 137.",
    ]

    # Job 157425671479, ci macos on mini-m5-1 (#2155's night, three runners for two build slots): the job-started hook
    # waited 167 s for a slot ("CI rule: holds a build slot after 167s"), the longest wait seen, and the job's own
    # timeout-minutes of 2 cancelled it as soon as the hook let go, before its first step. That is the 2-minute job
    # limit a manual dispatch keeps; it was every job's before this change, and read then as "timed out at 2m".
    SLOT_CUT = job_at("macos", "cancelled", "06:58:42", "07:01:37", [
        step(1, "Set up job", "success", "06:58:44", "06:58:45"),
        step(2, "Set up runner", "success", "06:58:45", "07:01:32"),
        step(3, CHECKOUT, "skipped", "07:01:32", "07:01:32"),
        step(4, "Build directory and caches", "skipped", "07:01:32", "07:01:32"),
        step(5, "Configure and build", "skipped", "07:01:32", "07:01:32"),
        step(6, "The tier_pr tests", "skipped", "07:01:32", "07:01:32"),
        step(12, "Complete runner", "success", "07:01:32", "07:01:32"),
        step(13, "Complete job", "success", "07:01:32", "07:01:32"),
    ])

    @staticmethod
    def waited(job, seconds):
        """The same record with the job-started hook lasting `seconds` longer, every later time moved with it."""
        def later(t):
            d = datetime.fromisoformat(t.replace("Z", "+00:00")) + timedelta(seconds=seconds)
            return d.strftime("%Y-%m-%dT%H:%M:%SZ")
        hook = next(st["number"] for st in job["steps"] if st["name"] == everywhere.FLEET_START_STEP)
        steps = []
        for st in job["steps"]:
            st = dict(st)
            if st["number"] > hook:
                st["started_at"] = later(st["started_at"])
            if st["number"] >= hook:
                st["completed_at"] = later(st["completed_at"])
            steps.append(st)
        return dict(job, completed_at=later(job["completed_at"]), steps=steps)

    @staticmethod
    def with_step(job, name, **changes):
        return dict(job, steps=[dict(st, **changes) if st["name"] == name else st for st in job["steps"]])

    def verdict(self, job, event, result="cancelled"):
        return everywhere.judge("core-everywhere", "2m", needs(macos=result), [job], [], event=event)

    def test_the_fleets_cut_is_timed_out_at_2m_not_red(self):
        # The cut job concluded failure, so its needed job's result is failure too, as in production.
        for event in ("pull_request", "push"):
            v = self.verdict(self.FLEET_CUT, event, "failure")
            self.assertEqual((v.state, v.marker), ("not-verified", "not verified: 1 timed out at 2m"), event)
            self.assertEqual(bad(v), [("android (hetzner-1-2)", "timed out (limit 2m)")])
            self.assertEqual(v.red, [])

    def test_a_failed_need_behind_a_cut_leg_is_not_red(self):
        # The needed job's failure is the cut leg's: no "(needed job; no leg of it listed)" row turns the check red.
        v = everywhere.judge("core-everywhere", "2m", needs(build="failure", apple="success"),
                             [self.FLEET_CUT, leg("core (macos)", "success")], [], event="pull_request")
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: 1 timed out at 2m"))
        self.assertEqual([r["name"] for r in v.rows if "needed job" in r["name"]], [])
        # Reversed: the same failed need beside a leg that was not cut stays red.
        v = everywhere.judge("core-everywhere", "2m", needs(build="failure"), [leg("core (macos)", "success")], [],
                             event="pull_request")
        self.assertEqual(v.state, "red")
        # And a red leg beside the cut keeps the check red.
        v = everywhere.judge("core-everywhere", "2m", needs(build="failure"),
                             [self.FLEET_CUT, leg("core (linux-gcc)", "failure")], [], event="pull_request")
        self.assertEqual(v.state, "red")

    def test_the_hooks_annotation_confirms_the_cut(self):
        # The completed hook writes FLEET_CUT_MESSAGE only when its watchdog fired. Read, it decides; a red
        # "Complete runner" without it (a chained hook's failure) is no cut, so the killed-looking step is red.
        v = self.verdict(dict(self.FLEET_CUT, annotations=self.FLEET_CUT_NOTES), "pull_request", "failure")
        self.assertEqual(bad(v), [("android (hetzner-1-2)", "timed out (limit 2m)")])
        notes = [m for m in self.FLEET_CUT_NOTES if "CI rule" not in m]
        v = self.verdict(dict(self.FLEET_CUT, annotations=notes), "pull_request", "failure")
        self.assertEqual((v.state, bad(v)), ("red", [("android (hetzner-1-2)", "failed")]))

    def test_a_step_red_on_its_own_just_before_the_2_minutes_is_red(self):
        # Red 117 s after the hook, its post steps killed after 120 s: within 5 s of the limit, but not the kill.
        job = self.with_step(self.FLEET_CUT, "Configure and build", completed_at="2026-12-22T10:35:47Z")
        v = self.verdict(dict(job, annotations=self.FLEET_CUT_NOTES), "pull_request", "failure")
        self.assertEqual((v.state, bad(v)), ("red", [("android (hetzner-1-2)", "failed")]))
        # 118 s is within KILL_SLACK_S of the limit: the kill, to the second.
        job = self.with_step(self.FLEET_CUT, "Configure and build", completed_at="2026-12-22T10:35:48Z")
        self.assertEqual(self.verdict(job, "pull_request", "failure").state, "not-verified")

    def test_the_fleets_cut_after_a_slot_wait_is_timed_out_at_2m(self):
        # 100 s waiting for a slot, then the watchdog's 2 minutes: 228 s from the job's start, inside its 6 minutes.
        job = self.waited(self.FLEET_CUT, 100)
        self.assertEqual(everywhere._seconds(job["started_at"], job["completed_at"]), 228)
        v = self.verdict(job, "pull_request", "failure")
        self.assertEqual(bad(v), [("android (hetzner-1-2)", "timed out (limit 2m)")])
        self.assertEqual(v.state, "not-verified")

    def test_witness_without_the_hooks_timing_a_red_step_is_red(self):
        # Reversed: the same failure, but the step ended red 60 s after the hook, before the 2 minutes: the code's own
        # red, which the watchdog's later kill does not excuse. And with no job-started hook in the record, or no
        # "Complete runner" red, nothing says the fleet stopped it: red, as before.
        early = self.with_step(self.FLEET_CUT, "Configure and build", completed_at="2026-12-22T10:34:50Z")
        no_hook = dict(self.FLEET_CUT, steps=[st for st in self.FLEET_CUT["steps"] if st["name"] != "Set up runner"])
        hook_green = self.with_step(self.FLEET_CUT, "Complete runner", conclusion="success")
        for job in (early, no_hook, hook_green):
            v = self.verdict(job, "pull_request", "failure")
            self.assertEqual((v.state, bad(v)), ("red", [("android (hetzner-1-2)", "failed")]))

    def test_a_step_red_before_the_cut_stays_red(self):
        # A step red 30 s in, then an always() step killed at the 2 minutes: red, named by the first red step.
        job = self.with_step(self.FLEET_CUT, "The NDK and Rust's Android target", conclusion="failure",
                             completed_at="2026-12-22T10:34:20Z")
        self.assertEqual(everywhere.red_step(job, job["steps"][1]["completed_at"], 120),
                         "The NDK and Rust's Android target")
        self.assertEqual(self.verdict(job, "pull_request", "failure").state, "red")

    def test_a_manual_dispatch_is_not_timed_by_the_fleet(self):
        # On a dispatch the fleet has no watchdog: a step red at 2 minutes there is the code's own red.
        v = self.verdict(self.FLEET_CUT, "workflow_dispatch", "failure")
        self.assertEqual((v.state, bad(v)), ("red", [("android (hetzner-1-2)", "failed")]))

    def test_the_job_limit_reached_waiting_for_a_slot_is_named_so(self):
        # The 2-minute job limit (a dispatch's, and every job's before this change): 167 s in the hook, cut after it.
        v = self.verdict(self.SLOT_CUT, "workflow_dispatch")
        self.assertEqual(bad(v), [("macos", "timed out waiting for a build slot (167s in the job-started hook; "
                                            "job limit 2m)")])
        self.assertEqual((v.state, v.marker), ("not-verified", "not verified: 1 timed out waiting for a build slot"))
        self.assertEqual(v.title, "core-everywhere (not verified: 1 timed out waiting for a build slot)")
        self.assertRegex(v.title, MARKER_RE)
        self.assertNotIn("at 2m", v.title)
        self.assertNotIn("failed", v.line)
        # On a pull request the job's own limit is 6 minutes: a wait of 355 s in the hook reaches it.
        job = self.waited(self.SLOT_CUT, 355 - 167)
        self.assertEqual(everywhere._seconds(job["started_at"], job["completed_at"]), 363)
        v = self.verdict(job, "pull_request")
        self.assertEqual(bad(v), [("macos", "timed out waiting for a build slot (355s in the job-started hook; "
                                            "job limit 6m)")])
        self.assertEqual(v.marker, "not verified: 1 timed out waiting for a build slot")

    def test_a_dispatch_cut_after_a_short_wait_is_timed_out_at_2m(self):
        # A dispatch's 2 minutes count from the job's start: 10 s in the hook, then cut at 2 minutes while working.
        job = job_at("macos", "cancelled", "06:58:42", "07:00:43", [
            step(1, "Set up job", "success", "06:58:43", "06:58:44"),
            step(2, "Set up runner", "success", "06:58:44", "06:58:54"),
            step(3, CHECKOUT, "success", "06:58:54", "06:58:57"),
            step(4, "The tier_pr tests", "cancelled", "06:58:57", "07:00:42"),
            step(12, "Complete runner", "success", "07:00:42", "07:00:43"),
        ])
        v = self.verdict(job, "workflow_dispatch")
        self.assertEqual(bad(v), [("macos", "timed out (job limit 2m, 10s of it waiting for a build slot)")])
        self.assertEqual(v.marker, "not verified: 1 timed out at 2m")

    def test_the_6_minute_limit_after_a_short_wait_is_not_a_slot_wait(self):
        # Reached only if the watchdog did not act: 30 s in the hook, then cancelled at 6 minutes, 330 s after the
        # hook ended. The 2 minutes were spent working: timed out at 2m, never "waiting for a build slot".
        job = job_at("macos", "cancelled", "06:58:42", "07:04:44", [
            step(1, "Set up job", "success", "06:58:43", "06:58:44"),
            step(2, "Set up runner", "success", "06:58:44", "06:59:14"),
            step(3, CHECKOUT, "success", "06:59:14", "06:59:17"),
            step(4, "The tier_pr tests", "cancelled", "06:59:17", "07:04:43"),
            step(12, "Complete runner", "success", "07:04:43", "07:04:44"),
        ])
        v = self.verdict(job, "pull_request")
        self.assertEqual(bad(v), [("macos", "timed out (limit 2m)")])

    def test_a_slot_wait_inside_the_job_limit_is_not_a_timeout(self):
        # 167 s in the hook and cancelled 8 s later is inside 6 minutes and inside the watchdog's 2: something else
        # cancelled it (a newer push). Named cancelled, with the wait, never timed out.
        v = self.verdict(self.SLOT_CUT, "pull_request")
        self.assertEqual(bad(v), [("macos", "cancelled (after 175s, 167s of it waiting for a build slot)")])
        self.assertEqual(v.marker, "not verified: 1 cancelled")

    def test_cancelled_after_the_2_minutes_from_the_hook_is_timed_out_at_2m(self):
        # GitHub's and the fleet's limits meet: cancelled 121 s after the hook ended.
        job = self.with_step(self.SLOT_CUT, "The tier_pr tests", conclusion="cancelled")
        job = dict(job, completed_at="2026-12-22T07:03:33Z")
        self.assertEqual(self.verdict(job, "pull_request").marker, "not verified: 1 timed out at 2m")

    def test_a_long_wait_then_a_pass_is_a_pass(self):
        job = self.waited(dict(self.FLEET_CUT, conclusion="success"), 150)
        v = self.verdict(job, "pull_request", "success")
        self.assertEqual((v.state, v.marker), ("passed", ""))

    def test_the_marker_orders_slot_waits_after_timeouts(self):
        legs = [dict(self.FLEET_CUT, name="a"), dict(self.waited(self.SLOT_CUT, 188), name="b"),
                leg("c", "cancelled", runner="")]
        v = everywhere.judge("core-everywhere", "2m", needs(macos="cancelled"), legs, [], event="pull_request")
        self.assertEqual(v.marker, "not verified: 1 timed out at 2m, 1 timed out waiting for a build slot, "
                                   "1 did not run")


# The job-level limits every workflow that runs this verdict must say (JOB_LIMIT_MINUTES on push and pull request,
# LIMIT on a manual dispatch; the nightly's prime 7200 where a workflow is also the nightly's).
PER_COMMIT = ("${{ github.event_name == 'workflow_dispatch' && %d || %d }}")
PRIME = ("${{ inputs.prime && 7200 || github.event_name == 'workflow_dispatch' && %d || %d }}")


def limit_problems(text, limit_minutes, job_minutes):
    """Each job-level timeout-minutes in a workflow's text that is not the per-commit limit, as (line, value), and
    each job that runs steps with no timeout-minutes at all, as (its line, "no timeout-minutes"): GitHub's default is
    360 minutes. A job that calls a workflow (uses:) takes none; the called workflow is checked itself. A job that runs
    only on a manual dispatch (`if: github.event_name == 'workflow_dispatch'`) is no per-commit job: the fleet does not
    time it, and its limit is its own (prax-upstream.yml's build, 7200)."""
    allowed = {PER_COMMIT % (limit_minutes, job_minutes), PRIME % (limit_minutes, job_minutes)}
    longer = {name: PER_COMMIT % (limit_minutes, minutes) for name, minutes in everywhere.LEG_LIMIT_MINUTES.items()}
    out, jobs, in_jobs = [], [], False
    for n, line in enumerate(text.splitlines(), 1):
        if re.match(r"^\S", line):
            in_jobs = line.rstrip() == "jobs:"
            if not in_jobs:
                jobs.append(None)
            continue
        if in_jobs and re.match(r"^  [A-Za-z0-9_-]+:\s*$", line):
            jobs.append({"line": n, "limits": [], "calls": False, "dispatch": False, "name": None})
            continue
        job = jobs[-1] if jobs else None
        if job is None:
            continue
        if re.match(r"^    uses:", line):
            job["calls"] = True
        if re.match(r"^    if:\s*github\.event_name == 'workflow_dispatch'\s*$", line):
            job["dispatch"] = True
        m = re.match(r"^    name:\s*(.*?)\s*$", line)
        if m:
            job["name"] = m.group(1)
        m = re.match(r"^    timeout-minutes:\s*(.*?)\s*$", line)
        if m:
            job["limits"].append((n, m.group(1)))
    for job in jobs:
        if job is None or job["dispatch"]:
            continue
        if not job["limits"] and not job["calls"]:
            out.append((job["line"], "no timeout-minutes"))
        # A leg with a longer limit of its own says that one and no other.
        wanted = {longer[job["name"]]} if job["name"] in longer else allowed
        out.extend((n, v) for n, v in job["limits"] if v not in wanted)
    return sorted(out)


class WorkflowLimits(unittest.TestCase):
    """Every workflow that runs everywhere.py times its jobs as the verdict reads them: a job limit the verdict does
    not know would name a slot wait as a 2-minute cut, or a cut as a cancel."""
    ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "workflows")

    def verdict_workflows(self):
        out = []
        for name in sorted(os.listdir(self.ROOT)):
            text = read(os.path.join(self.ROOT, name))
            calls = re.findall(r"python3 -I \.github/everywhere\.py \S+ (\S+)", text)
            if calls:
                out.append((name, text, calls))
        return out

    def test_every_verdict_workflow_times_its_jobs_as_the_verdict_reads_them(self):
        found = self.verdict_workflows()
        self.assertGreaterEqual(len(found), 19)  # core, app, the app layers', game's, v2-unified and ci
        names = {name for name, _, _ in found}
        # The workflows they call (ci.yml calls tailscale.yml), and any other that uses the per-commit form
        # (models.yml, tailscale-windows.yml, cancel-stale.yml, v2-parity.yml): each held to the same constant.
        form = re.compile(r"github\.event_name == 'workflow_dispatch' && \d+ \|\| \d+")
        for name in sorted(os.listdir(self.ROOT)):
            text = read(os.path.join(self.ROOT, name))
            if form.search(text):
                names.add(name)
            if name in {n for n, _, _ in found}:
                names.update(re.findall(r"uses: \./\.github/workflows/(\S+\.yml)", text))
        self.assertTrue({"tailscale.yml", "models.yml", "tailscale-windows.yml"} <= names, names)
        limit = everywhere.limit_seconds("2m") // 60
        for name in sorted(names):
            text = read(os.path.join(self.ROOT, name))
            with self.subTest(workflow=name):
                for calls in re.findall(r"python3 -I \.github/everywhere\.py \S+ (\S+)", text):
                    self.assertEqual(calls, "2m")
                self.assertEqual(limit_problems(text, limit, everywhere.JOB_LIMIT_MINUTES), [])

    def test_only_the_named_leg_has_a_longer_limit(self):
        def job(name, minutes):
            return f"jobs:\n  leg:\n    name: {name}\n    timeout-minutes: {PER_COMMIT % (2, minutes)}\n"
        self.assertEqual(limit_problems(job("v2-unified (macos-arm64)", 15), 2, 6), [])
        self.assertEqual(len(limit_problems(job("v2-unified (macos-arm64)", 6), 2, 6)), 1)
        self.assertEqual(len(limit_problems(job("app (macos)", 15), 2, 6)), 1)

    def test_the_job_limit_covers_the_longest_slot_wait_seen(self):
        # 167 s (SlotWait.SLOT_CUT) plus the 2 minutes and the job's own set-up and post steps (about 15 s).
        self.assertGreaterEqual(everywhere.JOB_LIMIT_MINUTES * 60, 167 + 120 + 15 + 30)

    def test_witness_a_2_minute_job_limit_is_refused(self):
        text = "jobs:\n  a:\n    runs-on: [self-hosted]\n    timeout-minutes: 2\n  b:\n    timeout-minutes: " \
               + PER_COMMIT % (2, 6) + "\n  c:\n    timeout-minutes: " + PER_COMMIT % (2, 9) + "\n"
        self.assertEqual(limit_problems(text, 2, 6), [(4, "2"), (8, PER_COMMIT % (2, 9))])

    def test_witness_a_job_without_a_limit_is_refused(self):
        text = ("on:\n  push:\njobs:\n  a:\n    runs-on: [self-hosted]\n    steps:\n      - run: true\n"
                "  b:\n    uses: ./.github/workflows/x.yml\n  c:\n    runs-on: [self-hosted]\n    timeout-minutes: "
                + PER_COMMIT % (2, 6) + "\n  d:\n    if: github.event_name == 'workflow_dispatch'\n"
                "    timeout-minutes: 7200\n  e:\n    if: github.event_name != 'workflow_dispatch'\n"
                "    timeout-minutes: 7200\n")
        self.assertEqual(limit_problems(text, 2, 6), [(4, "no timeout-minutes"), (18, "7200")])


if __name__ == "__main__":
    unittest.main(verbosity=2)
