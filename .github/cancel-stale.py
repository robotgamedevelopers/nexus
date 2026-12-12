#!/usr/bin/env python3
"""Cancel CI runs that no longer test anything anyone will merge, so the fleet's three macOS runners serve current heads.

Run by .github/workflows/cancel-stale.yml, on one of two events:

  pull_request closed   cancels every queued or in-progress pull_request run of that PR's head branch (a closed or
                        merged PR's runs test a head nobody will look at; the per-PR concurrency groups never cancel them,
                        since no newer run joins the group).
  push to v2            cancels every queued push run on v2 whose commit is an ancestor of the pushed one: a later merge
                        supersedes it. Runs on the pushed commit, and runs already in progress, are left alone. main is
                        never touched (the workflow runs on no push to main, and only v2 runs are listed).

This run never cancels itself. A run that finishes or starts between listing and cancelling answers 409, which is fine.

  python3 .github/cancel-stale.py closed BRANCH HEAD_REPO
  python3 .github/cancel-stale.py push SHA
Environment: GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_RUN_ID; GITHUB_API_URL optional.
"""
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request


def _api():
    return os.environ.get("GITHUB_API_URL", "https://api.github.com")


def _repo():
    return os.environ["GITHUB_REPOSITORY"]


def _token():
    return os.environ["GITHUB_TOKEN"]


def _own():
    return int(os.environ.get("GITHUB_RUN_ID", "0"))


def call(method, path, query=None):
    url = f"{_api()}/repos/{_repo()}/{path}"
    if query:
        url += "?" + urllib.parse.urlencode(query)
    req = urllib.request.Request(url, method=method, headers={
        "Authorization": f"Bearer {_token()}",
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
    own = _own()
    total, seen = 0, set()
    for _ in range(5):
        n = 0
        for run in [r for r in runs(event, branch, statuses) if r["id"] != own and r["id"] not in seen]:
            why = pick(run)
            if why:
                seen.add(run["id"])
                n += cancel(run, why)
        total += n
        if n == 0:
            break
    return total


def cancel(run, why):
    run_id = urllib.parse.quote(str(run["id"]), safe="")
    try:
        call("POST", f"actions/runs/{run_id}/cancel")
        print(f"cancelled {run['id']} {run['name']} {run['head_sha'][:12]}: {why}")
        return 1
    except urllib.error.HTTPError as e:
        e.close()
        if e.code in (404, 409):  # deleted, finished, or not yet queued, since it was listed
            print(f"skipped {run['id']} {run['name']}: {e.code} {e.reason}")
            return 0
        raise


def closed(branch, head_repo):
    if not branch or not head_repo:
        print("0 cancelled: missing branch or head repository")
        return

    def pick(run):
        if (run.get("head_repository") or {}).get("full_name") == head_repo:
            return f"its pull request from {branch} is closed"
        return None
    n = sweep("pull_request", branch, ("queued", "in_progress", "waiting", "pending", "requested"), pick)
    print(f"{n} cancelled for closed {head_repo}:{branch}")


def push(sha):
    if not sha:
        sys.exit("cancel-stale.py: push requires a non-empty SHA")
    ancestor = {}
    q_sha = urllib.parse.quote(sha, safe="")

    def pick(run):
        old = run["head_sha"]
        if old == sha:
            return None
        if old not in ancestor:
            # "ahead": the pushed commit is ahead of old, so old is its ancestor and superseded. A run on any commit that
            # is not an ancestor (newer, or off a rewritten history) is left alone.
            q_old = urllib.parse.quote(old, safe="")
            try:
                ancestor[old] = call("GET", f"compare/{q_old}...{q_sha}")["status"] == "ahead"
            except urllib.error.HTTPError as e:
                e.close()
                if e.code in (404, 422):
                    ancestor[old] = False
                else:
                    raise
        return f"v2 moved on to {sha[:12]}" if ancestor[old] else None
    n = sweep("push", "v2", ("queued", "waiting", "pending", "requested"), pick)
    print(f"{n} cancelled for v2 at {sha[:12]}")


if __name__ == "__main__":
    if len(sys.argv) == 4 and sys.argv[1] == "closed":
        closed(sys.argv[2], sys.argv[3])
    elif len(sys.argv) == 3 and sys.argv[1] == "push":
        push(sys.argv[2])
    else:
        sys.exit(__doc__)
