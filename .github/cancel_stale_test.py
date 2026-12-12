#!/usr/bin/env python3
"""cancel-stale's closed-PR match (.github/cancel-stale.py closed_pick) over planted runs, without the network: a run is
the closed pull request's by its number; a run naming another pull request is kept; a run naming none (GitHub empties
pull_requests once a PR closes) is taken by its head repository only when no other open pull request shares the branch.
Run: python3 -I .github/cancel_stale_test.py"""
import importlib.util
import os
import unittest
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
with mock.patch.dict(os.environ, {"GITHUB_REPOSITORY": "robotgamedevelopers/nexus", "GITHUB_TOKEN": "planted"}):
    spec = importlib.util.spec_from_file_location("cancel_stale", os.path.join(HERE, "cancel-stale.py"))
    cancel_stale = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cancel_stale)

REPO = "robotgamedevelopers/nexus"


def run(*numbers, repo=REPO):
    return {"id": 1, "name": "ci", "head_sha": "a" * 40, "head_repository": {"full_name": repo},
            "pull_requests": [{"number": n, "base": {"ref": "main"}} for n in numbers]}


def pick(r, shared=False, number=2014):
    return cancel_stale.closed_pick(r, number, REPO, shared)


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


if __name__ == "__main__":
    unittest.main(verbosity=2)
