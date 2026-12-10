#!/usr/bin/env python3
"""The -everywhere verdict (.github/everywhere.py) over planted leg results, without the network: it passes only when
every required leg finished and passed, and names each other leg's cause. Run: python3 -I .github/everywhere_test.py"""
import io
import json
import os
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import everywhere  # noqa: E402

OWN = "app-ui-kit-everywhere"


def leg(name, conclusion, runner="amd-2-1", took=30, status="completed"):
    start = "2026-12-10T06:00:00Z"
    end = f"2026-12-10T06:{took // 60:02d}:{took % 60:02d}Z"
    return {"name": name, "status": status, "conclusion": conclusion, "runner_name": runner,
            "started_at": start, "completed_at": end}


def needs(**results):
    return {k: {"result": v, "outputs": {}} for k, v in results.items()}


ALL_GREEN = [leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (macos)", "success"),
             leg("app-ui-kit (windows-msvc)", "success")]


def judge(legs, need_results, optional=()):
    return everywhere.judge(OWN, "2m", need_results, legs, list(optional))


class Verdict(unittest.TestCase):
    def test_every_leg_passed(self):
        rows, failing, excused, notes = judge(ALL_GREEN, needs(linux="success", macos="success", windows="success"))
        self.assertEqual(failing, [])
        self.assertEqual(excused, [])
        self.assertEqual(len(rows), 3)
        self.assertEqual(everywhere.verdict_line(OWN, rows, failing, excused), f"{OWN}: every leg passed (3)")

    def test_failed_leg_fails(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "failure")]
        _, failing, _, _ = judge(legs, needs(linux="success", macos="success", windows="failure"))
        self.assertEqual(failing, [("app-ui-kit (windows-msvc)", "failed")])

    def test_timed_out_leg_fails_and_is_named_a_timeout(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=120)]
        rows, failing, excused, _ = judge(legs, needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(failing, [("app-ui-kit (windows-msvc)", "timed out (limit 2m)")])
        line = everywhere.verdict_line(OWN, rows, failing, excused)
        self.assertIn("timed out (limit 2m): app-ui-kit (windows-msvc)", line)
        self.assertNotIn("failed", line)

    def test_timed_out_conclusion_fails(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "timed_out")]
        _, failing, _, _ = judge(legs, needs(linux="success", macos="success", windows="failure"))
        self.assertEqual(failing, [("app-ui-kit (windows-msvc)", "timed out (limit 2m)")])

    def test_no_runner_fails(self):
        # PR #1250: both Windows legs were cancelled without ever getting a runner, and the old verdict passed.
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0),
                                leg("app-ui-kit (windows-clang-cl)", "cancelled", runner=None, took=0)]
        _, failing, _, _ = judge(legs, needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(failing, [("app-ui-kit (windows-clang-cl)", "never got a runner"),
                                   ("app-ui-kit (windows-msvc)", "never got a runner")])

    def test_cancelled_midway_fails(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=40)]
        _, failing, _, _ = judge(legs, needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(failing, [("app-ui-kit (windows-msvc)", "cancelled")])

    def test_skipped_and_unfinished_fail(self):
        legs = [ALL_GREEN[0], leg("app-ui-kit (macos)", "skipped"),
                leg("app-ui-kit (windows-msvc)", None, status="in_progress")]
        _, failing, _, _ = judge(legs, needs(linux="success", macos="skipped", windows="success"))
        self.assertEqual(failing, [("app-ui-kit (macos)", "skipped"),
                                   ("app-ui-kit (windows-msvc)", "did not finish (in_progress)")])

    def test_needed_job_missing_from_the_list_fails(self):
        # The job list shows only green legs, but a needed job did not pass: the needed job decides.
        _, failing, _, _ = judge(ALL_GREEN[:2], needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(failing, [("windows (needed job; no leg of it listed)", "cancelled")])

    def test_needed_job_with_no_result_fails(self):
        _, failing, _, _ = judge(None, needs(linux="success", macos=""))
        self.assertEqual(failing, [("macos", "missing")])

    def test_no_needs_fails(self):
        _, failing, _, _ = judge(ALL_GREEN, {})
        self.assertEqual(failing, [("(no needed job)", "missing")])

    def test_api_unreadable_judges_by_needs(self):
        rows, failing, _, _ = judge(None, needs(linux="success", macos="success", windows="success"))
        self.assertEqual(failing, [])
        self.assertEqual([n for n, _, _ in rows], ["linux", "macos", "windows"])
        _, failing, _, _ = judge(None, needs(linux="success", macos="cancelled", windows="success"))
        self.assertEqual(failing, [("macos", "cancelled")])

    def test_empty_job_list_judges_by_needs(self):
        _, failing, _, notes = judge([], needs(linux="success", windows="cancelled"))
        self.assertEqual(failing, [("windows", "cancelled")])
        self.assertTrue(notes)

    def test_optional_leg_is_named_and_excused(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0)]
        rows, failing, excused, _ = judge(legs, needs(linux="success", macos="success", windows="cancelled"),
                                          optional=["app-ui-kit (windows-*)"])
        self.assertEqual(failing, [])
        self.assertEqual(excused, [("app-ui-kit (windows-msvc)", "never got a runner")])
        line = everywhere.verdict_line(OWN, rows, failing, excused)
        self.assertIn("optional, not passed: app-ui-kit (windows-msvc) (never got a runner)", line)
        self.assertIn("app-ui-kit (windows-msvc)  never got a runner (optional)", "\n".join(everywhere.table(rows)))

    def test_optional_does_not_excuse_another_leg(self):
        legs = [leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (macos)", "cancelled", took=120),
                leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0)]
        _, failing, excused, _ = judge(legs, needs(linux="success", macos="cancelled", windows="cancelled"),
                                       optional=["app-ui-kit (windows-*)"])
        self.assertEqual(failing, [("app-ui-kit (macos)", "timed out (limit 2m)")])
        self.assertEqual(len(excused), 1)

    def test_optional_matching_nothing_is_noted(self):
        _, _, _, notes = judge(ALL_GREEN, needs(linux="success"), optional=["app-ui-kit (freebsd)"])
        self.assertTrue(any("matches no leg" in n for n in notes))

    def test_limit(self):
        self.assertEqual(everywhere.limit_seconds("2m"), 120)
        self.assertEqual(everywhere.limit_seconds("90s"), 90)
        self.assertEqual(everywhere.limit_seconds("1h"), 3600)
        with self.assertRaises(ValueError):
            everywhere.limit_seconds("soon")


class Main(unittest.TestCase):
    """main() end to end, with the API planted: exit status, the per-leg table and the step summary."""

    def run_main(self, legs, need_results, optional="", api_error=False):
        with tempfile.NamedTemporaryFile("r", suffix=".md", delete=False) as f:
            summary = f.name
        env = {"NEEDS": json.dumps(need_results), "OPTIONAL": optional, "GITHUB_STEP_SUMMARY": summary}
        api = mock.patch.object(everywhere, "legs_from_api",
                                side_effect=OSError("no network") if api_error else None,
                                return_value=legs)
        out = io.StringIO()
        with mock.patch.dict(os.environ, env), api, redirect_stdout(out):
            code = everywhere.main(["everywhere.py", OWN, "2m"])
        with open(summary) as f:
            md = f.read()
        os.unlink(summary)
        return code, out.getvalue(), md

    def test_green(self):
        code, out, md = self.run_main(ALL_GREEN, needs(linux="success", macos="success", windows="success"))
        self.assertEqual(code, 0)
        self.assertIn("app-ui-kit (macos)", out)
        self.assertTrue(out.rstrip().endswith(f"{OWN}: every leg passed (3)"))
        self.assertIn("| app-ui-kit (macos) | passed | required |", md)

    def test_pr_1250_is_red(self):
        legs = [leg("app-ui-kit (linux-gcc)", "success"), leg("app-ui-kit (linux-clang)", "success"),
                leg("app-ui-kit (macos)", "success"),
                leg("app-ui-kit (windows-msvc)", "cancelled", runner="", took=0),
                leg("app-ui-kit (windows-clang-cl)", "cancelled", runner="", took=0)]
        code, out, md = self.run_main(legs, needs(linux="success", macos="success", windows="cancelled"))
        self.assertEqual(code, 1)
        self.assertIn("::error title=app-ui-kit-everywhere::app-ui-kit (windows-msvc): never got a runner", out)
        self.assertIn("not every leg passed (2 of 5)", out)
        self.assertIn("| app-ui-kit (windows-clang-cl) | never got a runner | required |", md)

    def test_api_down_still_strict(self):
        code, out, _ = self.run_main(None, needs(linux="success", windows="cancelled"), api_error=True)
        self.assertEqual(code, 1)
        self.assertIn("could not list this run's legs", out)

    def test_needs_missing_is_red(self):
        out = io.StringIO()
        with mock.patch.dict(os.environ, {}, clear=True), redirect_stdout(out):
            self.assertEqual(everywhere.main(["everywhere.py", OWN, "2m"]), 1)
        self.assertIn("NEEDS", out.getvalue())

    def test_optional_named_in_summary(self):
        legs = ALL_GREEN[:2] + [leg("app-ui-kit (windows-msvc)", "cancelled", took=120)]
        code, out, md = self.run_main(legs, needs(linux="success", macos="success", windows="cancelled"),
                                      optional="app-ui-kit (windows-msvc)")
        self.assertEqual(code, 0)
        self.assertIn("(optional, so it does not decide", out)
        self.assertIn("| app-ui-kit (windows-msvc) | timed out (limit 2m) | optional |", md)
        self.assertIn("optional, not passed: app-ui-kit (windows-msvc) (timed out (limit 2m))", md)


if __name__ == "__main__":
    unittest.main(verbosity=2)
