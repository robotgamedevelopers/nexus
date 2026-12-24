#!/usr/bin/env python3
"""Cancel CI runs that no longer test anything anyone will merge, so the fleet's two macOS runners serve current heads.

Run by .github/workflows/cancel-stale.yml, on one of two events:

  pull_request closed   cancels every queued or in-progress pull_request run of that PR's head branch (a closed or
                        merged PR's runs test a head nobody will look at; the per-PR concurrency groups never cancel them,
                        since no newer run joins the group).
  push to v2            cancels every queued push run on v2 whose commit is an ancestor of the pushed one: a later merge
                        supersedes it. Runs on the pushed commit, and runs already in progress, are left alone. main is
                        never touched (the workflow runs on no push to main, and only v2 runs are listed).
  pull_request ready_for_review
                        deletes the superseded runs on the pull request's head: a pull_request run of a workflow, on
                        that very head, that ended cancelled while a newer run of the same workflow on the same head
                        exists. The per-PR concurrency group cancels the older run the moment the newer one is queued
                        (the draft's run when the draft is marked ready, or a second run GitHub starts for the one
                        event, as on #2339). Jobs cancelled before they were evaluated keep their name as written, with
                        the expressions unexpanded ("core (${{ matrix.target }})", "core-everywhere${{ ... }}"), so no
                        job of the newer run has that name and GitHub reads the cancelled row as the check's latest
                        result: the pull request reads red for a run nobody needs. Deleting the run takes its check
                        rows off the pull request. A run in which any job ended other than success, skipped, neutral or
                        cancelled, or any step ended failed or timed out before its job was
                        cancelled, is kept, so a real failure is never removed; a run not yet completed is looked at
                        again (six passes, ten seconds apart) and then left alone.

This run never cancels itself. A run that finishes or starts between listing and cancelling answers 409, which is fine.

  python3 .github/cancel-stale.py closed BRANCH HEAD_REPO
  python3 .github/cancel-stale.py push SHA
  python3 .github/cancel-stale.py superseded SHA
Environment: GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_RUN_ID; GITHUB_API_URL optional.
"""
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

API = os.environ.get("GITHUB_API_URL", "https://api.github.com")
REPO = os.environ["GITHUB_REPOSITORY"]
TOKEN = os.environ["GITHUB_TOKEN"]
OWN = int(os.environ.get("GITHUB_RUN_ID", "0"))


def call(method, path, query=None):
    url = f"{API}/repos/{REPO}/{path}"
    if query:
        url += "?" + urllib.parse.urlencode(query)
    req = urllib.request.Request(url, method=method, headers={
        "Authorization": f"Bearer {TOKEN}",
        "Accept": "application/vnd.github+json",
        "X-GitHub-Api-Version": "2022-11-28",
    })
    with urllib.request.urlopen(req, timeout=20) as r:
        body = r.read()
        return json.loads(body) if body else None


def runs(event, branch, statuses):
    for status in statuses:
        page = 1
        while True:
            got = call("GET", "actions/runs", {"event": event, "branch": branch, "status": status,
                                               "per_page": 100, "page": page})["workflow_runs"]
            yield from got
            if len(got) < 100:
                break
            page += 1


def sweep(event, branch, statuses, pick):
    """List every matching run first, then cancel the ones pick names (cancelling while paging would shift later pages
    and skip runs); repeat until a pass cancels nothing, at most five passes. pick(run) is a reason, or None to keep."""
    total, seen = 0, set()
    for _ in range(5):
        n = 0
        for run in [r for r in runs(event, branch, statuses) if r["id"] != OWN and r["id"] not in seen]:
            why = pick(run)
            if why:
                seen.add(run["id"])
                n += cancel(run, why)
        total += n
        if n == 0:
            break
    return total


def cancel(run, why):
    try:
        call("POST", f"actions/runs/{run['id']}/cancel")
        print(f"cancelled {run['id']} {run['name']} {run['head_sha'][:12]}: {why}")
        return 1
    except urllib.error.HTTPError as e:
        if e.code == 409:  # finished, or not yet queued, since it was listed
            print(f"skipped {run['id']} {run['name']}: {e.code} {e.reason}")
            return 0
        raise


def closed(branch, head_repo):
    def pick(run):
        if (run.get("head_repository") or {}).get("full_name") == head_repo:
            return f"its pull request from {branch} is closed"
        return None
    n = sweep("pull_request", branch, ("queued", "in_progress", "waiting", "pending", "requested"), pick)
    print(f"{n} cancelled for closed {head_repo}:{branch}")


def push(sha):
    ancestor = {}

    def pick(run):
        old = run["head_sha"]
        if old == sha:
            return None
        if old not in ancestor:
            # "ahead": the pushed commit is ahead of old, so old is its ancestor and superseded. A run on any commit that
            # is not an ancestor (newer, or off a rewritten history) is left alone.
            ancestor[old] = call("GET", f"compare/{old}...{sha}")["status"] == "ahead"
        return f"v2 moved on to {sha[:12]}" if ancestor[old] else None
    n = sweep("push", "v2", ("queued", "waiting", "pending", "requested"), pick)
    print(f"{n} cancelled for v2 at {sha[:12]}")


# A job that ended so told nothing against the newer run on the same head; any other end (failure, timed_out,
# action_required, stale, startup_failure) is a result someone may need, and keeps its run.
NOTHING_TOLD = {None, "success", "skipped", "neutral", "cancelled"}


def ends(job):
    """How a job, and each of its steps, ended: a job whose test step failed and which was then cancelled ends
    cancelled, and is red all the same (.github/everywhere.py). The runner's own last step, which the fleet's hook
    fails when a job is stopped, is not a result."""
    yield job["conclusion"]
    for step in job.get("steps") or []:
        if step["name"] != "Complete runner":
            yield step["conclusion"]


def shares_no_pull_request(run, newer):
    """True when GitHub names the pull requests of both runs and none is the same: two on one head commit."""
    a, b = ({p["number"] for p in r.get("pull_requests") or []} for r in (run, newer))
    return bool(a and b and not a & b)


def paged(path, key, query):
    page = 1
    while True:
        got = call("GET", path, dict(query, per_page=100, page=page))[key]
        yield from got
        if len(got) < 100:
            return
        page += 1


def superseded(sha, passes=6, pause=10):
    deleted, kept = set(), set()
    for n in range(passes):
        if n:
            time.sleep(pause)
        newest, older = {}, []
        for run in paged("actions/runs", "workflow_runs", {"event": "pull_request", "head_sha": sha}):
            wf = run["workflow_id"]
            if wf not in newest or run["id"] > newest[wf]["id"]:
                if wf in newest:
                    older.append(newest[wf])
                newest[wf] = run
            else:
                older.append(run)
        waiting = 0
        for run in older:
            rid = run["id"]
            if rid == OWN or rid in deleted or rid in kept:
                continue
            if run["status"] != "completed":
                waiting += 1
                continue
            if run["conclusion"] != "cancelled" or shares_no_pull_request(run, newest[run["workflow_id"]]):
                kept.add(rid)
                continue
            told = sorted({end for j in paged(f"actions/runs/{rid}/jobs", "jobs", {"filter": "all"}) for end in ends(j)}
                          - NOTHING_TOLD)
            if told:
                print(f"kept {rid} {run['name']}: a job or step in it ended {', '.join(told)}")
                kept.add(rid)
                continue
            try:
                call("DELETE", f"actions/runs/{rid}")
                by = newest[run["workflow_id"]]["id"]
                print(f"deleted {rid} {run['name']} {sha[:12]}: cancelled, superseded by run {by} on the same head")
                deleted.add(rid)
            except urllib.error.HTTPError as e:
                if e.code == 403:  # a fork's pull request: the run's token cannot write actions
                    print(f"not deleted {rid} {run['name']}: {e.code} {e.reason}")
                    kept.add(rid)
                elif e.code == 409:  # busy since it was listed: looked at again
                    waiting += 1
                elif e.code != 404:  # 404: gone since it was listed
                    raise
        if not waiting:
            break
    print(f"{len(deleted)} superseded runs deleted on {sha[:12]}")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "closed":
        closed(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 3 and sys.argv[1] == "push":
        push(sys.argv[2])
    elif len(sys.argv) == 3 and sys.argv[1] == "superseded":
        superseded(sys.argv[2])
    else:
        sys.exit(__doc__)
