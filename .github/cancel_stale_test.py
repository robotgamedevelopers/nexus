#!/usr/bin/env python3
"""cancel-stale's closed-PR match (.github/cancel-stale.py closed_pick) over planted runs, without the network: a run is
the closed pull request's by its number; a run naming another pull request is kept; a run naming none (GitHub empties
pull_requests once a PR closes) is taken by its head repository only when no other open pull request shares the branch.
Run: python3 -I .github/cancel_stale_test.py"""
import importlib.util
import io
import os
import unittest
import urllib.error
from contextlib import redirect_stdout
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
with mock.patch.dict(os.environ, {"GITHUB_REPOSITORY": "robotgamedevelopers/nexus", "GITHUB_TOKEN": "planted"}):
    spec = importlib.util.spec_from_file_location("cancel_stale", os.path.join(HERE, "cancel-stale.py"))
    cancel_stale = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cancel_stale)

REPO = "robotgamedevelopers/nexus"


CLOSED_AT = "2026-12-12T16:00:00Z"


def run(*numbers, repo=REPO, rid=1, created="2026-12-12T15:50:00Z"):
    return {"id": rid, "name": "ci", "head_sha": "a" * 40, "head_repository": {"full_name": repo},
            "created_at": created, "pull_requests": [{"number": n, "base": {"ref": "main"}} for n in numbers]}


def pick(r, shared=False, number=2014, closed_at=CLOSED_AT):
    return cancel_stale.closed_pick(r, number, REPO, shared, closed_at)


class FakeGitHub:
    """The REST calls closed() makes, planted: the pull request (its state read again before each pass), the open pull
    requests from its branch, the runs, and each cancel (or a 403, as a fork's read-only token gets)."""

    def __init__(self, runs, states=("closed",), closed_at=CLOSED_AT, cancel_status=None):
        self.runs, self.states, self.closed_at, self.cancel_status = runs, list(states), closed_at, cancel_status
        self.cancelled, self.pr_reads = [], 0

    def __call__(self, method, path, query=None):
        if method == "GET" and path == "pulls/2014":
            state = self.states[min(self.pr_reads, len(self.states) - 1)]
            self.pr_reads += 1
            return {"number": 2014, "state": state, "closed_at": self.closed_at if state == "closed" else None}
        if method == "GET" and path == "pulls":
            if query["head"].startswith(":"):  # GitHub refuses a head with no owner
                raise urllib.error.HTTPError(path, 422, "Unprocessable Entity", {}, None)
            return []
        if method == "GET" and path == "actions/runs":
            if query.get("page", 1) > 1 or query["status"] != "queued":
                return {"workflow_runs": []}
            return {"workflow_runs": [r for r in self.runs if r["id"] not in self.cancelled]}
        if method == "POST" and path.startswith("actions/runs/") and path.endswith("/cancel"):
            if self.cancel_status:
                raise urllib.error.HTTPError(path, self.cancel_status, "Forbidden", {}, None)
            self.cancelled.append(int(path.split("/")[2]))
            return None
        raise AssertionError(f"unexpected call {method} {path}")


def closed(fake, head_repo=REPO):
    out = io.StringIO()
    with mock.patch.object(cancel_stale, "call", fake), redirect_stdout(out):
        cancel_stale.closed(2014, "rowan/topic", head_repo)
    return out.getvalue()


class ClosedPick(unittest.TestCase):
    def test_run_naming_the_closed_number_is_cancelled(self):
        self.assertIn("#2014", pick(run(2014)))
        self.assertIn("#2014", pick(run(2014), shared=True))

    def test_run_of_another_pull_request_from_the_same_branch_is_kept(self):
        self.assertIsNone(pick(run(2015)))
        self.assertIsNone(pick(run(2015), shared=True))

    def test_run_naming_the_closed_number_and_another_is_kept(self):
        self.assertIsNone(pick(run(2014, 2015)))

    def test_emptied_pull_requests_taken_by_branch_only_when_not_shared(self):
        self.assertIn("pull_requests empty", pick(run()))
        self.assertIsNone(pick(run(), shared=True))

    def test_emptied_pull_requests_from_another_repository_is_kept(self):
        self.assertIsNone(pick(run(repo="someone/nexus")))
        r = run()
        r["head_repository"] = None
        self.assertIsNone(pick(r))
        r = run()
        r["pull_requests"] = None
        self.assertIsNotNone(pick(r))


    def test_run_created_after_the_close_is_kept(self):
        self.assertIsNone(pick(run(created="2026-12-12T16:00:01Z")))
        self.assertIsNone(pick(run(2014, created="2026-12-12T16:00:01Z")))
        self.assertIsNotNone(pick(run(created=CLOSED_AT)))
        r = run()
        del r["created_at"]
        self.assertIsNone(pick(r))


class Closed(unittest.TestCase):
    def test_cancels_the_closed_pull_requests_runs_only(self):
        fake = FakeGitHub([run(rid=1), run(rid=2, created="2026-12-12T16:05:00Z"), run(2015, rid=3)])
        out = closed(fake)
        self.assertEqual(fake.cancelled, [1])
        self.assertIn("1 cancelled for closed #2014", out)

    def test_reopened_before_the_sweep_cancels_nothing(self):
        fake = FakeGitHub([run(rid=1)], states=("open",))
        out = closed(fake)
        self.assertEqual(fake.cancelled, [])
        self.assertIn("open again", out)

    def test_reopened_after_the_first_read_cancels_nothing(self):
        # Read closed when the sweep starts, open again when read before its first pass of cancels.
        fake = FakeGitHub([run(rid=1)], states=("closed", "open"))
        closed(fake)
        self.assertEqual(fake.pr_reads, 2)
        self.assertEqual(fake.cancelled, [])

    def test_fork_403_is_logged_and_not_red(self):
        fake = FakeGitHub([run(rid=1, repo="someone/nexus")], cancel_status=403)
        out = closed(fake, head_repo="someone/nexus")
        self.assertEqual(fake.cancelled, [])
        self.assertIn("403", out)
        self.assertIn("fork", out)

    def test_deleted_fork_is_logged_and_not_red(self):
        # A fork deleted before its pull request closed: the event's head.repo is null, so HEAD_REPO is empty.
        fake = FakeGitHub([run(rid=1, repo="someone/nexus")], cancel_status=403)
        out = closed(fake, head_repo="")
        self.assertEqual(fake.cancelled, [])
        self.assertIn("deleted", out)
        self.assertEqual(fake.pr_reads, 0)

    def test_403_on_our_own_branch_is_red(self):
        fake = FakeGitHub([run(rid=1)], cancel_status=403)
        with self.assertRaises(urllib.error.HTTPError) as cm:
            closed(fake)
        cm.exception.close()


if __name__ == "__main__":
    unittest.main(verbosity=2)
