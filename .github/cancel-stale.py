#!/usr/bin/env python3
"""Cancel CI runs that no longer test anything anyone will merge, so the fleet's three macOS runners serve current heads.

Run by .github/workflows/cancel-stale.yml, on one of two events (on main, only the first: main's runs are never
cancelled, so main's workflow has no push event; the branch v2's has both):

  pull_request closed   cancels every queued or in-progress pull_request run of that PR, matched by its number (a closed
                        or merged PR's runs test a head nobody will look at; the per-PR concurrency groups never cancel
                        them, since no newer run joins the group). The PR is read again first and before each pass: one
                        open again keeps every run, and only runs created at or before its closed_at are taken. A run is
                        the PR's when its pull_requests names that number and no other. GitHub empties pull_requests once the PR closes, so a run naming none is
                        taken by its head branch and repository, and only when no other open PR has that head: a
                        second PR from the same branch keeps its runs. A fork's PR (a read-only token, so a cancel
                        answers 403) is said and left, never red.
  push to v2            cancels every queued push run on v2 whose commit is an ancestor of the pushed one: a later merge
                        supersedes it. Runs on the pushed commit, and runs already in progress, are left alone. main is
                        never touched (the workflow runs on no push to main, and only v2 runs are listed).

This run never cancels itself. A run that finishes or starts between listing and cancelling answers 409, which is fine.

  python3 .github/cancel-stale.py closed NUMBER BRANCH HEAD_REPO
  python3 .github/cancel-stale.py push SHA
Environment: GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_RUN_ID; GITHUB_API_URL optional.
"""
import json
import os
import sys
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


def sweep(event, branch, statuses, pick, still=None):
    """List every matching run first, then cancel the ones pick names (cancelling while paging would shift later pages
    and skip runs); repeat until a pass cancels nothing, at most five passes. pick(run) is a reason, or None to keep.
    still(), when given, is asked before each pass; when it answers False the sweep stops there."""
    total, seen = 0, set()
    for _ in range(5):
        if still is not None and not still():
            break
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


def closed_pick(run, number, head_repo, branch_shared, closed_at):
    """Whether run belongs to the closed pull request number: a reason to cancel it, or None to keep it. Only a run
    created at or before the close (closed_at, ISO 8601 UTC as GitHub gives both) is ever taken: a later one belongs to
    a reopened pull request, or to another from the branch. A run whose pull_requests names the number and no other is
    its run; one naming any other is that PR's. GitHub empties pull_requests once a PR closes, so a run naming none is
    taken by its head repository, and only when no other open pull request shares the head branch (branch_shared)."""
    created = run.get("created_at")
    if not created or not closed_at or created > closed_at:
        return None
    numbers = {pr.get("number") for pr in run.get("pull_requests") or []}
    if numbers:
        return f"its pull request #{number} is closed" if numbers == {number} else None
    if branch_shared:
        return None
    if (run.get("head_repository") or {}).get("full_name") != head_repo:
        return None
    return f"its pull request #{number} is closed (pull_requests empty; no other open pull request from its branch)"


def closed(number, branch, head_repo):
    """Cancel the closed pull request's runs. Its state is read again first and before each pass of cancels: one open
    again keeps every run. A fork's pull request runs this with a read-only token, whose cancel answers 403: that is
    said, and the run is not red. So is a fork deleted before its PR closed: the event gives no head repository
    (HEAD_REPO empty), so there is nothing to match its runs by, and its runs ran on a read-only token anyway."""
    if not head_repo:
        print(f"#{number}'s head repository was deleted (a deleted fork): its runs cannot be matched and are left to "
              "run out; nothing cancelled")
        return
    state = {}

    def still_closed():
        pr = call("GET", f"pulls/{number}")
        state["closed_at"] = pr.get("closed_at")
        if pr.get("state") != "closed" or not state["closed_at"]:
            print(f"#{number} is open again: its runs are kept")
            return False
        return True

    if not still_closed():
        return
    try:
        swept(number, branch, head_repo, state, still_closed)
    except urllib.error.HTTPError as e:
        if e.code == 403 and head_repo != REPO:
            print(f"#{number} is from the fork {head_repo}: this run's token is read-only (403 {e.reason}), so its runs "
                  "are left to run out; nothing cancelled")
            e.close()
            return
        raise


def swept(number, branch, head_repo, state, still_closed):
    owner = head_repo.split("/")[0]
    others = [pr["number"] for pr in call("GET", "pulls", {"state": "open", "head": f"{owner}:{branch}",
                                                           "per_page": 100}) if pr["number"] != number]
    if others:
        print(f"{branch} is also the head of open pull requests {others}: only runs naming #{number} are cancelled")
    n = sweep("pull_request", branch, ("queued", "in_progress", "waiting", "pending", "requested"),
              lambda run: closed_pick(run, number, head_repo, bool(others), state["closed_at"]), still_closed)
    print(f"{n} cancelled for closed #{number} ({head_repo}:{branch})")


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


if __name__ == "__main__":
    if len(sys.argv) == 5 and sys.argv[1] == "closed" and sys.argv[2].isdigit():
        closed(int(sys.argv[2]), sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 3 and sys.argv[1] == "push":
        push(sys.argv[2])
    else:
        sys.exit(__doc__)
