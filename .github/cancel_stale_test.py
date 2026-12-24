#!/usr/bin/env python3
"""cancel-stale.py's superseded mode over planted runs, without the network: it deletes a cancelled pull_request run on
the head only when a newer run of the same workflow on that head exists and no job or step in it failed (or timed out),
never the newest run, never its own, and looks again at a run still cancelling.
Run: python3 -I .github/cancel_stale_test.py
"""
import importlib.util
import io
import os
import sys
import unittest
import urllib.error
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
os.environ.update(GITHUB_REPOSITORY="example/repo", GITHUB_TOKEN="planted", GITHUB_RUN_ID="900")
spec = importlib.util.spec_from_file_location("cancel_stale", os.path.join(HERE, "cancel-stale.py"))
cs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cs)

HEAD = "a" * 40


def run(rid, wf, conclusion="cancelled", status="completed", name=None, prs=()):
    return {"pull_requests": [{"number": n} for n in prs], "id": rid, "workflow_id": wf, "status": status, "conclusion": conclusion, "name": name or f"wf{wf}",
            "head_sha": HEAD}


class Planted:
    """A fake GitHub: runs on HEAD (each pass may show a later state), jobs per run, the DELETEs made."""

    def __init__(self, passes, jobs, refuse=()):
        self.passes, self.jobs, self.deleted, self.listed = passes, jobs, [], 0
        self.refuse = list(refuse)  # the answers of the first DELETEs, by HTTP code

    def call(self, method, path, query=None):
        if method == "DELETE":
            if self.refuse:
                raise urllib.error.HTTPError(path, self.refuse.pop(0), "planted", {}, None)
            self.deleted.append(int(path.rsplit("/", 1)[1]))
            return None
        assert method == "GET", method
        if path == "actions/runs":
            assert query["head_sha"] == HEAD and query["event"] == "pull_request", query
            got = self.passes[min(self.listed, len(self.passes) - 1)] if query["page"] == 1 else []
            self.listed += query["page"] == 1
            return {"workflow_runs": got}
        rid = int(path.split("/")[2])
        # A job is planted as its conclusion, or as (conclusion, [(step, conclusion), ...]).
        planted = [c if isinstance(c, tuple) else (c, []) for c in self.jobs.get(rid, [])]
        jobs = [{"conclusion": c, "steps": [{"name": n, "conclusion": e} for n, e in steps]} for c, steps in planted]
        return {"jobs": jobs if query["page"] == 1 else []}


def sweep(passes, jobs=None, refuse=()):
    fake = Planted(passes, jobs or {}, refuse)
    real = cs.call
    cs.call = fake.call
    try:
        with redirect_stdout(io.StringIO()):
            cs.superseded(HEAD, passes=4, pause=0)
    finally:
        cs.call = real
    return fake


class Superseded(unittest.TestCase):
    def test_never_evaluated_run_is_deleted(self):
        # #2339: core's run cancelled at once by a second run of core on the same head; every job cancelled, no step.
        fake = sweep([[run(10, 1), run(20, 1, "success")]], {10: ["cancelled", "cancelled", "skipped"]})
        self.assertEqual(fake.deleted, [10])

    def test_newest_is_never_deleted(self):
        # The newest run of a workflow is kept even when it was cancelled (the pull request closed, say).
        fake = sweep([[run(10, 1), run(20, 1)]], {10: ["cancelled"], 20: ["cancelled"]})
        self.assertEqual(fake.deleted, [10])

    def test_a_lone_cancelled_run_is_kept(self):
        # Nothing on this head superseded it: its rows are the head's only answer for that workflow.
        fake = sweep([[run(10, 1), run(11, 2, "success")]], {10: ["cancelled"]})
        self.assertEqual(fake.deleted, [])

    def test_a_failed_job_keeps_its_run(self):
        for ended in ("failure", "timed_out", "startup_failure"):
            with self.subTest(ended=ended):
                fake = sweep([[run(10, 1), run(20, 1, "success")]], {10: ["cancelled", ended]})
                self.assertEqual(fake.deleted, [])

    def test_a_step_that_failed_before_its_job_was_cancelled_keeps_the_run(self):
        # The job ends cancelled, and the failure its test step found is in this run alone.
        for ended in ("failure", "timed_out"):
            with self.subTest(ended=ended):
                fake = sweep([[run(10, 1), run(20, 1, "success")]],
                             {10: [("cancelled", [("Build", "success"), ("Test", ended), ("Upload", "cancelled")])]})
                self.assertEqual(fake.deleted, [])

    def test_the_runners_own_last_step_is_not_a_result(self):
        fake = sweep([[run(10, 1), run(20, 1, "success")]],
                     {10: [("cancelled", [("Build", "cancelled"), ("Complete runner", "failure")])]})
        self.assertEqual(fake.deleted, [10])

    def test_another_pull_requests_run_supersedes_nothing(self):
        # Two pull requests on one head commit: neither's run replaces the other's.
        fake = sweep([[run(10, 1, prs=[7]), run(20, 1, "success", prs=[8])]], {10: ["cancelled"]})
        self.assertEqual(fake.deleted, [])
        fake = sweep([[run(10, 1, prs=[7]), run(20, 1, "success", prs=[7])]], {10: ["cancelled"]})
        self.assertEqual(fake.deleted, [10])

    def test_a_busy_delete_is_tried_again_and_a_refused_one_is_not(self):
        runs = [[run(10, 1), run(20, 1, "success")]]
        self.assertEqual(sweep(runs, {10: ["cancelled"]}, refuse=[409]).deleted, [10])
        fake = sweep(runs, {10: ["cancelled"]}, refuse=[403])
        self.assertEqual((fake.deleted, fake.listed), ([], 1))

    def test_a_run_that_did_not_end_cancelled_is_kept(self):
        fake = sweep([[run(10, 1, "failure"), run(11, 2, "success"), run(20, 1, "success"), run(21, 2, "success")]],
                     {10: ["failure"], 11: ["success"]})
        self.assertEqual(fake.deleted, [])

    def test_own_run_is_never_deleted(self):
        fake = sweep([[run(900, 3), run(901, 3, "success")]], {900: ["cancelled"]})
        self.assertEqual(fake.deleted, [])

    def test_a_run_still_cancelling_is_looked_at_again(self):
        first = [run(10, 1, None, "in_progress"), run(20, 1, None, "queued")]
        then = [run(10, 1), run(20, 1, None, "queued")]
        fake = sweep([first, then], {10: ["cancelled"]})
        self.assertEqual(fake.deleted, [10])
        self.assertEqual(fake.listed, 2)

    def test_still_running_after_every_pass_is_left_alone(self):
        fake = sweep([[run(10, 1, None, "in_progress"), run(20, 1, None, "queued")]], {10: ["cancelled"]})
        self.assertEqual(fake.deleted, [])
        self.assertEqual(fake.listed, 4)

    def test_order_of_listing_does_not_matter(self):
        fake = sweep([[run(30, 1, "success"), run(10, 1), run(20, 1)]], {10: ["cancelled"], 20: ["cancelled"]})
        self.assertEqual(sorted(fake.deleted), [10, 20])


if __name__ == "__main__":
    unittest.main(verbosity=1)
