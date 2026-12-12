#!/usr/bin/env python3
"""cancel-stale.py's run selection and cancel sequence, over runs recorded from the API (cancel-stale-fixtures.json:
PR #1755's branch while stalled, its old head's runs queued and the new head's pending; push, workflow_dispatch and
schedule runs). No network: the API is a fake, and urlopen refuses to be called. Run: python3 -I .github/cancel_stale_test.py"""
import copy
import importlib.util
import io
import json
import os
import re
import unittest
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("cancel_stale", os.path.join(HERE, "cancel-stale.py"))
cs = importlib.util.module_from_spec(spec)
spec.loader.exec_module(cs)

with open(os.path.join(HERE, "cancel-stale-fixtures.json")) as f:
    FIX = json.load(f)

REPO = "robotgamedevelopers/nexus"
BRANCH = "stella/test-jobsunit"
PR = 1755
OLD, NEW = "d3db7df0be", "21447d818e"
OWN_PATH = ".github/workflows/cancel-stale.yml"


def no_network(*a, **k):
    raise AssertionError("the network was called")


urllib.request.urlopen = no_network


def everything():
    return copy.deepcopy(FIX["jobsunit"] + FIX["push"] + FIX["wd"] + FIX["sched"])


def new_sha():
    return next(r["head_sha"] for r in FIX["jobsunit"] if r["head_sha"].startswith(NEW))


def ids(picks):
    return [r["id"] for r, _ in picks]


class FakeApi:
    """Answers GET actions/runs from a run list, filtered as GitHub filters (event, branch, status), 100 a page; records
    each POST; a run id in `gone` answers 409; a run id in `sticky` stays listed after its cancel."""

    def __init__(self, runs, gone=(), sticky=(), pr=None, busy=()):
        self.runs, self.gone, self.sticky, self.posts = runs, set(gone), set(sticky), []
        self.pr = pr or {"state": "open", "head": {"sha": new_sha()}}
        self.busy = set(busy)  # run ids with a job in progress whatever the run's status reads

    def call(self, method, path, query=None):
        if method == "GET" and path == f"pulls/{PR}":
            return self.pr
        if method == "GET" and path.startswith("actions/runs/") and path.endswith("/jobs"):
            run_id = int(path.split("/")[2])
            assert query == {"filter": "latest", "per_page": 100}, query
            return {"jobs": [{"status": "completed"}, {"status": "in_progress" if run_id in self.busy else "queued"}]}
        if method == "GET" and path == "actions/runs":
            got = [r for r in self.runs if r["event"] == query["event"] and r["head_branch"] == query["branch"]
                   and r["status"] == query["status"]]
            p = query["page"]
            return {"workflow_runs": got[(p - 1) * 100:p * 100]}
        if method == "POST":
            run_id = int(path.split("/")[2])
            self.posts.append((run_id, path.split("/")[3]))
            if run_id in self.gone:
                raise urllib.error.HTTPError(path, 409, "Conflict", {}, None)
            if run_id not in self.sticky:
                for r in self.runs:
                    if r["id"] == run_id:
                        r["status"], r["conclusion"] = "completed", "cancelled"
            return None
        raise AssertionError((method, path))


class Select(unittest.TestCase):
    def test_synchronize_takes_the_old_heads_unfinished_runs_only(self):
        picks = cs.select(everything(), "synchronize", PR, BRANCH, REPO, new_sha())
        want = sorted(r["id"] for r in FIX["jobsunit"] if r["head_sha"].startswith(OLD) and r["status"] != "completed")
        self.assertEqual(ids(picks), want)
        self.assertEqual(len(want), 18)
        self.assertTrue(all(r["status"] == "queued" for r, _ in picks))

    def test_synchronize_never_takes_the_new_head(self):
        picks = cs.select(everything(), "synchronize", PR, BRANCH, REPO, new_sha())
        self.assertFalse([r for r, _ in picks if r["head_sha"].startswith(NEW)])

    def test_closed_takes_every_unfinished_run_of_the_pull_request(self):
        picks = cs.select(everything(), "closed", PR, BRANCH, REPO)
        want = sorted(r["id"] for r in FIX["jobsunit"] if r["status"] != "completed")
        self.assertEqual(ids(picks), want)
        self.assertEqual(len(want), 38)

    def test_never_a_push_schedule_or_dispatch_run_even_on_the_branch(self):
        runs = everything()
        for r in runs:
            if r["event"] != "pull_request":
                r["head_branch"], r["status"], r["head_sha"] = BRANCH, "queued", "0" * 40
                r["head_repository"] = {"full_name": REPO}
                r["pull_requests"] = []
        for mode in ("closed", "synchronize"):
            picked = [r for r, _ in cs.select(runs, mode, PR, BRANCH, REPO, new_sha())]
            self.assertTrue(picked)
            self.assertEqual({r["event"] for r in picked}, {"pull_request"}, mode)

    def test_never_main_or_v2(self):
        runs = everything()
        for branch in ("main", "v2"):
            self.assertEqual(cs.select(runs, "closed", PR, branch, REPO), [], branch)

    def test_never_another_pull_requests_run_on_the_same_branch(self):
        runs = everything()
        other = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"][0]
        other["pull_requests"] = [{"number": 999}]
        self.assertNotIn(other["id"], ids(cs.select(runs, "closed", PR, BRANCH, REPO)))
        self.assertIn(other["id"], ids(cs.select(runs, "closed", 999, BRANCH, REPO)))

    def test_a_run_naming_no_pull_request_is_taken_as_this_ones(self):
        runs = everything()
        r = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"][0]
        r["pull_requests"] = []
        self.assertIn(r["id"], ids(cs.select(runs, "closed", PR, BRANCH, REPO)))

    def test_never_a_forks_same_named_branch(self):
        runs = everything()
        r = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"][0]
        r["head_repository"] = {"full_name": "someone/nexus"}
        self.assertNotIn(r["id"], ids(cs.select(runs, "closed", PR, BRANCH, REPO)))

    def test_never_itself_or_its_own_workflow(self):
        runs = everything()
        queued = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"]
        queued[1]["path"] = OWN_PATH
        picks = ids(cs.select(runs, "closed", PR, BRANCH, REPO, own_id=queued[0]["id"], own_path=OWN_PATH))
        self.assertNotIn(queued[0]["id"], picks)
        self.assertNotIn(queued[1]["id"], picks)


class Sequence(unittest.TestCase):
    def run_it(self, api, mode="synchronize", head=None):
        lines, slept = [], []
        n = cs.pull_request(api, mode, PR, BRANCH, REPO, (head or new_sha()) if mode == "synchronize" else None,
                            own_path=OWN_PATH, grace=20, sleep=slept.append, out=lines.append)
        return n, lines, slept

    def test_a_late_synchronize_job_cancels_nothing(self):
        # Pushes B then C close together; B's job runs after C's runs exist. B's job must not force-cancel C's runs
        # (they are not started, and their head is not B): it reads the live head, C, and stops.
        runs = everything()
        b = next(r["head_sha"] for r in runs if r["head_sha"].startswith(OLD))
        api = FakeApi(runs, pr={"state": "open", "head": {"sha": new_sha()}})
        n, lines, _ = self.run_it(api, head=b)
        self.assertEqual((n, api.posts), (0, []))
        self.assertEqual(lines, [f"0 cancelled for #{PR} synchronize ({REPO}:{BRANCH}): its head is now "
                                 f"{new_sha()[:12]}, not {b[:12]}: that push's job will act"])
        # C's own job then acts, on B's runs only; C's runs are all still unfinished.
        n, _, _ = self.run_it(api)
        self.assertEqual(n, 18)
        self.assertTrue(all(r["status"] != "completed" for r in runs if r["head_sha"] == new_sha()))

    def test_closed_cancels_nothing_once_reopened(self):
        api = FakeApi(everything(), pr={"state": "open", "head": {"sha": new_sha()}})
        n, lines, _ = self.run_it(api, "closed")
        self.assertEqual((n, api.posts), (0, []))
        self.assertTrue(lines[0].endswith(": it is open again"))

    def test_a_queued_run_with_a_job_in_progress_gets_cancel_first(self):
        runs = everything()
        old = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"]
        api = FakeApi(runs, sticky={old[0]["id"]}, busy={old[0]["id"], old[1]["id"]})
        n, lines, slept = self.run_it(api)
        self.assertEqual(n, 18)
        self.assertEqual(slept, [20])
        self.assertEqual([h for i, h in api.posts if i == old[0]["id"]], ["cancel", "force-cancel"])
        self.assertEqual([h for i, h in api.posts if i == old[1]["id"]], ["cancel"])
        self.assertEqual([h for i, h in api.posts if i == old[2]["id"]], ["force-cancel"])

    def test_at_most_the_cap(self):
        runs = everything()
        base = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"][0]
        for k in range(cs.MAX_CANCELS + 30):
            extra = copy.deepcopy(base)
            extra["id"] = 10 ** 12 + k
            runs.append(extra)
        api = FakeApi(runs)
        n, _, _ = self.run_it(api)
        self.assertEqual(n, cs.MAX_CANCELS)

    def test_a_queued_run_is_force_cancelled_and_logged(self):
        api = FakeApi(everything())
        n, lines, slept = self.run_it(api)
        self.assertEqual(n, 18)
        self.assertEqual({how for _, how in api.posts}, {"force-cancel"})
        self.assertEqual(slept, [])
        for line in lines[:-1]:
            self.assertRegex(line, r"^force-cancelled \d+ [\w-]+ d3db7df0be.. queued: #1755 moved on to 21447d818e")
        self.assertEqual(lines[-1], f"18 cancelled for #{PR} synchronize ({REPO}:{BRANCH})")

    def test_an_in_progress_run_gets_cancel_then_force_cancel_if_it_stalls(self):
        runs = everything()
        old = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"]
        old[0]["status"] = "in_progress"
        old[1]["status"] = "in_progress"
        api = FakeApi(runs, sticky={old[0]["id"]})
        n, lines, slept = self.run_it(api)
        self.assertEqual(slept, [20])
        self.assertEqual([h for i, h in api.posts if i == old[0]["id"]], ["cancel", "force-cancel"])
        self.assertEqual([h for i, h in api.posts if i == old[1]["id"]], ["cancel"])
        self.assertTrue(any(re.match(rf"force-cancelled {old[0]['id']} .* still in_progress after 20 s", l)
                            for l in lines))

    def test_a_run_finished_since_listing_is_skipped_not_fatal(self):
        runs = everything()
        gone = [r for r in runs if r["head_sha"].startswith(OLD) and r["status"] == "queued"][0]["id"]
        api = FakeApi(runs, gone={gone})
        n, lines, _ = self.run_it(api)
        self.assertEqual(n, 17)
        self.assertTrue(any(l.startswith(f"skipped {gone} ") for l in lines))

    def test_closed_cancels_both_heads_and_touches_nothing_else(self):
        api = FakeApi(everything(), pr={"state": "closed", "head": {"sha": new_sha()}})
        n, _, _ = self.run_it(api, "closed")
        self.assertEqual(n, 38)
        posted = {i for i, _ in api.posts}
        by_id = {r["id"]: r for r in FIX["jobsunit"] + FIX["push"] + FIX["wd"] + FIX["sched"]}
        self.assertEqual({by_id[i]["event"] for i in posted}, {"pull_request"})


class Push(unittest.TestCase):
    """v2's push sweep, kept as it was: queued v2 push runs on an ancestor of the pushed commit get a plain cancel."""

    def test_only_queued_v2_push_runs_on_ancestors(self):
        runs = everything()
        push = sorted((r for r in runs if r["event"] == "push"), key=lambda r: r["id"])
        self.assertTrue(len(push) >= 3 and all(r["head_branch"] == "v2" for r in push))
        pushed = push[-1]["head_sha"]  # the recorded runs are all on one commit: make two older and one diverged
        push[0]["head_sha"] = "f" * 40  # not an ancestor: left alone
        push[1]["head_sha"], push[2]["head_sha"] = "a" * 40, "b" * 40
        for r in runs:  # a pull request's queued run on v2 as its head branch is never a push run
            if r["event"] == "pull_request" and r["status"] == "queued":
                r["head_branch"] = "v2"
                break

        class V2(FakeApi):
            def call(self, method, path, query=None):
                if path.startswith("compare/"):
                    old = path[len("compare/"):].split("...")[0]
                    return {"status": "diverged" if old == "f" * 40 else "ahead"}
                return FakeApi.call(self, method, path, query)
        want = {r["id"] for r in push if r["status"] == "queued" and r["head_sha"] not in (pushed, "f" * 40)}
        api = V2(runs)
        import contextlib
        with contextlib.redirect_stdout(io.StringIO()):
            cs.push(api, pushed)
        posted = {i: how for i, how in api.posts}
        self.assertEqual(set(posted), want)
        self.assertEqual(len(want), 2)
        self.assertEqual(set(posted.values()), {"cancel"})


class PushCap(unittest.TestCase):
    def test_push_mode_stops_at_the_cap(self):
        base = copy.deepcopy(FIX["push"][0])
        runs = []
        for k in range(cs.MAX_CANCELS + 30):
            r = copy.deepcopy(base)
            r["id"], r["head_sha"] = 10 ** 12 + k, "a" * 40
            runs.append(r)

        class V2(FakeApi):
            def call(self, method, path, query=None):
                if path.startswith("compare/"):
                    return {"status": "ahead"}
                return FakeApi.call(self, method, path, query)
        api = V2(runs)
        import contextlib
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            cs.push(api, "b" * 40)
        self.assertEqual(len(api.posts), cs.MAX_CANCELS)
        self.assertIn(f"stopped at {cs.MAX_CANCELS} cancels", out.getvalue())


class Api(unittest.TestCase):
    def test_calls_are_paced(self):
        now, slept = [100.0], []

        def sleep(s):
            slept.append(round(s, 3))
            now[0] += s

        class R:
            def __enter__(self): return self
            def __exit__(self, *a): return False
            def read(self): return b"{}"
        api = cs.Api(REPO, "t", interval=0.5, sleep=sleep, clock=lambda: now[0])
        saved, cs.urllib.request.urlopen = cs.urllib.request.urlopen, lambda *a, **k: R()
        try:
            for _ in range(3):
                api.call("GET", "x")
        finally:
            cs.urllib.request.urlopen = saved
        self.assertEqual(slept, [0.5, 0.5])

    def test_rate_limit_waits(self):
        self.assertEqual(cs.rate_limit_wait(429, {"Retry-After": "7"}, 0), 7.0)
        self.assertEqual(cs.rate_limit_wait(403, {"X-RateLimit-Remaining": "0", "X-RateLimit-Reset": "1030"}, 1000), 30.0)
        self.assertEqual(cs.rate_limit_wait(403, {"X-RateLimit-Remaining": "0", "X-RateLimit-Reset": "9999"}, 0), 60.0)
        self.assertIsNone(cs.rate_limit_wait(403, {}, 0))  # a plain refusal is not retried
        self.assertIsNone(cs.rate_limit_wait(409, {"Retry-After": "1"}, 0))


class Main(unittest.TestCase):
    def test_a_fork_is_skipped_with_a_line_and_no_call(self):
        env = {"GITHUB_REPOSITORY": REPO, "GITHUB_TOKEN": "t", "GITHUB_RUN_ID": "1"}
        saved = dict(os.environ)
        os.environ.update(env)
        out = io.StringIO()
        import contextlib
        try:
            with contextlib.redirect_stdout(out):
                cs.main(["x", "closed", "5", BRANCH, "someone/nexus"])
                cs.main(["x", "synchronize", "5", BRANCH, "someone/nexus", "abc"])
        finally:
            os.environ.clear()
            os.environ.update(saved)
        self.assertEqual(out.getvalue().count("skipped #5: from the fork someone/nexus"), 2)

    def test_own_path_from_the_workflow_ref(self):
        os.environ["GITHUB_WORKFLOW_REF"] = f"{REPO}/{OWN_PATH}@refs/pull/7/merge"
        self.assertEqual(cs.own_path(), OWN_PATH)


class Workflow(unittest.TestCase):
    def test_the_workflow_runs_only_on_pull_request_events_it_names_and_skips_forks(self):
        with open(os.path.join(HERE, "workflows", "cancel-stale.yml")) as f:
            text = f.read()
        on = re.search(r"^on:\n((?:  .*\n)+)", text, re.M).group(1)
        self.assertRegex(on, r"types: \[[^\]]*synchronize[^\]]*\]")
        self.assertRegex(on, r"types: \[[^\]]*closed[^\]]*\]")
        self.assertNotIn("pull_request_target", on)
        self.assertNotRegex(on, r"workflow_dispatch|schedule")
        if re.search(r"^  push:", on, re.M):  # v2's: only the v2 sweep
            self.assertRegex(on, r"  push:\n    branches: \[v2\]\n")
        self.assertRegex(text, r"permissions:\n  actions: write\n  contents: read\n")
        self.assertIn("github.event.pull_request.head.repo.full_name == github.repository", text)

    def test_the_timeout_fits_the_cap_at_the_pace(self):
        with open(os.path.join(HERE, "workflows", "cancel-stale.yml")) as f:
            minutes = int(re.search(r"^    timeout-minutes: (\d+)$", f.read(), re.M).group(1))
        # a minute for the runner and the sparse checkout, on top of the paced worst case
        self.assertGreaterEqual(minutes * 60, cs.worst_case_seconds() + 60)


if __name__ == "__main__":
    unittest.main()
