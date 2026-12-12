#!/usr/bin/env python3
"""Cancel CI runs that no longer test anything anyone will merge, so the fleet's runners serve current heads.

Run by .github/workflows/cancel-stale.yml, on these events:

  pull_request synchronize  cancels that pull request's own pull_request runs whose head_sha is not the new head.
  pull_request closed       cancels every pull_request run of that pull request (a closed or merged PR's runs test a
                            head nobody will look at, and no newer run joins their concurrency group to cancel them).
  push to v2                (v2's workflow only) cancels every queued push run on v2 whose commit is an ancestor of the
                            pushed one: a later merge supersedes it. Runs on the pushed commit, and runs already in
                            progress, are left alone. main's workflow never runs this mode.

Why this exists when every workflow already has a concurrency group with cancel-in-progress for pull requests: GitHub's
own cancel stalls. A superseded run stays `queued` with every job finished or cancelled, and the new head's runs sit
`pending` behind it in the same group; a plain POST .../cancel stalls the same way. Only POST .../force-cancel clears it.
So a run that has not started (queued, waiting, pending, requested) is force-cancelled at once: no step of it is running,
so nothing's cleanup is skipped. A run in progress gets the plain cancel first, so its always() steps still run, and is
force-cancelled only if it is still not finished after GRACE seconds.

Which runs a pull request mode touches (select() below; .github/cancel_stale_test.py plants each rule):
  - event pull_request only: never a push, schedule or workflow_dispatch run, on any branch;
  - its head branch, from its head repository (a same-named branch of a fork is another pull request);
  - not another pull request's run: a run that names pull requests and not this one is left alone (one branch can head
    two pull requests); a run that names none (GitHub drops the list once a PR closes) is taken as this one's;
  - not finished, and not a run of this workflow (this run never cancels itself);
  - synchronize: head_sha differs from the new head. closed: any head_sha.
Before anything, a pull request mode reads the pull request: synchronize acts only while its live head is the event's
head (a late job must not cancel a newer head's runs), closed only while it is still closed. A run whose status reads
queued is force-cancelled only if none of its latest jobs is in progress (the run's status can lag); else it takes the
plain-cancel-then-force path.
A pull request from a fork is skipped with a log line: its pull_request token is read-only. pull_request_target would
give a write token, but runs in the base's context next to fork code; it is not worth it for a cancel, so it is not used.

Every API call is paced (INTERVAL seconds apart, at least) and a rate-limit answer (403/429 with a reset) waits and
retries; at most MAX_CANCELS runs are cancelled per invocation, in every mode. worst_case_seconds() is the time that
takes (8.2 min at the defaults); the workflow's timeout-minutes fits it with a minute to spare, as the test checks.
Each cancel is logged: id, workflow, head_sha, status.
A run that finishes between listing and cancelling answers 409, which is logged and fine.

  python3 .github/cancel-stale.py synchronize NUMBER BRANCH HEAD_REPO HEAD_SHA
  python3 .github/cancel-stale.py closed NUMBER BRANCH HEAD_REPO
  python3 .github/cancel-stale.py push SHA
Environment: GITHUB_TOKEN (actions: write), GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_WORKFLOW_REF; GITHUB_API_URL,
CANCEL_STALE_INTERVAL (0.5), CANCEL_STALE_GRACE (20) optional.
"""
import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

NOT_STARTED = ("queued", "waiting", "pending", "requested")
ACTIVE = NOT_STARTED + ("in_progress",)
MAX_CANCELS = 100  # 5 superseded heads of v2's 20 workflows; the next event takes any rest


class Api:
    """The REST calls, paced: at least `interval` seconds between two calls, and a rate-limited answer waits for the
    reset (at most 60 s a time, three tries)."""

    def __init__(self, repo, token, base="https://api.github.com", interval=0.5, sleep=time.sleep, clock=time.monotonic):
        self.repo, self.token, self.base, self.interval = repo, token, base, interval
        self.sleep, self.clock, self.last = sleep, clock, None

    def call(self, method, path, query=None):
        url = f"{self.base}/repos/{self.repo}/{path}"
        if query:
            url += "?" + urllib.parse.urlencode(query)
        for attempt in range(3):
            if self.last is not None:
                wait = self.last + self.interval - self.clock()
                if wait > 0:
                    self.sleep(wait)
            self.last = self.clock()
            req = urllib.request.Request(url, method=method, headers={
                "Authorization": f"Bearer {self.token}",
                "Accept": "application/vnd.github+json",
                "X-GitHub-Api-Version": "2022-11-28",
            })
            try:
                with urllib.request.urlopen(req, timeout=20) as r:
                    body = r.read()
                    return json.loads(body) if body else None
            except urllib.error.HTTPError as e:
                wait = rate_limit_wait(e.code, e.headers, time.time())
                if wait is None or attempt == 2:
                    raise
                print(f"rate limited ({e.code}); waiting {wait:.0f} s")
                self.sleep(wait)


def rate_limit_wait(code, headers, now):
    """Seconds to wait before retrying a rate-limited answer, or None if the answer is not a rate limit."""
    if code not in (403, 429):
        return None
    if headers.get("Retry-After"):
        return min(60.0, float(headers["Retry-After"]))
    if headers.get("X-RateLimit-Remaining") == "0" and headers.get("X-RateLimit-Reset"):
        return min(60.0, max(1.0, float(headers["X-RateLimit-Reset"]) - now))
    return None if code == 403 else 10.0


def list_runs(api, event, branch, statuses):
    """Every run of that event and branch in any of the statuses, each once."""
    found = {}
    for status in statuses:
        page = 1
        while True:
            got = api.call("GET", "actions/runs", {"event": event, "branch": branch, "status": status,
                                                   "per_page": 100, "page": page})["workflow_runs"]
            for r in got:
                found.setdefault(r["id"], r)
            if len(got) < 100:
                break
            page += 1
    return list(found.values())


def select(runs, mode, number, branch, head_repo, head_sha=None, own_id=0, own_path=None):
    """The pull request mode's picks: [(run, why)], in id order. Pure: the rules in the module docstring."""
    picks = []
    for r in sorted(runs, key=lambda r: r["id"]):
        if r.get("event") != "pull_request" or r.get("head_branch") != branch:
            continue
        if (r.get("head_repository") or {}).get("full_name") != head_repo:
            continue
        if r.get("status") not in ACTIVE or r["id"] == own_id or (own_path and r.get("path") == own_path):
            continue
        prs = [p.get("number") for p in r.get("pull_requests") or []]
        if prs and number not in prs:
            continue
        if mode == "synchronize":
            if r.get("head_sha") == head_sha:
                continue
            picks.append((r, f"#{number} moved on to {head_sha[:12]}"))
        elif mode == "closed":
            picks.append((r, f"#{number} is closed"))
        else:
            raise ValueError(mode)
    return picks


def post(api, run, how, why, out=print):
    """POST cancel or force-cancel; True if GitHub took it. A 409 (finished since it was listed) is logged."""
    line = f"{run['id']} {run.get('name')} {run.get('head_sha', '')[:12]} {run.get('status')}"
    try:
        api.call("POST", f"actions/runs/{run['id']}/{how}")
    except urllib.error.HTTPError as e:
        if e.code == 409:
            out(f"skipped {line}: {how} answered {e.code} {e.reason}")
            e.close()
            return False
        raise
    out(f"{how}led {line}: {why}" if how == "cancel" else f"force-cancelled {line}: {why}")
    return True


def live(api, mode, number, head_sha, out=print):
    """None if the event still describes the pull request, else why not. synchronize events can be handled late (the
    job queued while newer pushes landed): a job for head B that ran after head C's runs exist would force-cancel C's
    runs, and C's job would then cancel B's, leaving the pull request no CI on its head. So act only while the pull
    request's live head is the event's head; and on closed, only while it is still closed (not reopened)."""
    pr = api.call("GET", f"pulls/{number}")
    if mode == "synchronize" and (pr.get("head") or {}).get("sha") != head_sha:
        return f"its head is now {(pr.get('head') or {}).get('sha', '?')[:12]}, not {head_sha[:12]}: that push's job will act"
    if mode == "closed" and pr.get("state") != "closed":
        return f"it is {pr.get('state')} again"
    return None


def running(api, run):
    """True if a run whose status reads queued has a job in progress (the run's status can lag its jobs')."""
    jobs = api.call("GET", f"actions/runs/{run['id']}/jobs", {"filter": "latest", "per_page": 100})
    return any(j.get("status") == "in_progress" for j in (jobs or {}).get("jobs", []))


def pull_request(api, mode, number, branch, head_repo, head_sha=None, own_id=0, own_path=None, grace=20.0,
                 sleep=time.sleep, out=print):
    """Check the event is current; list, pick, cancel; then, after grace, force-cancel any in-progress pick still not
    finished. A pick that has not started is force-cancelled at once, unless one of its jobs is in progress."""
    stale = live(api, mode, number, head_sha, out)
    if stale:
        out(f"0 cancelled for #{number} {mode} ({head_repo}:{branch}): {stale}")
        return 0
    picks = select(list_runs(api, "pull_request", branch, ACTIVE), mode, number, branch, head_repo, head_sha, own_id,
                   own_path)[:MAX_CANCELS]
    done, gentle = 0, {}
    for run, why in picks:
        how = "force-cancel" if run["status"] in NOT_STARTED and not running(api, run) else "cancel"
        if post(api, run, how, why, out):
            done += 1
            if how == "cancel":
                gentle[run["id"]] = why
    if gentle:
        sleep(grace)
        for run in list_runs(api, "pull_request", branch, ACTIVE):
            if run["id"] in gentle:
                post(api, run, "force-cancel", gentle[run["id"]] + f"; still {run['status']} after {grace:.0f} s", out)
    out(f"{done} cancelled for #{number} {mode} ({head_repo}:{branch})")
    return done


def worst_case_seconds(interval=0.5, grace=20.0, cap=MAX_CANCELS, listed=MAX_CANCELS + 100, latency=1.0):
    """The longest a pull request mode takes, rate-limit waits aside: each call `interval` (the pace) plus `latency`
    (an answer's time, allowed in full). One GET of the pull request; two listings of ACTIVE (each status a page, plus a
    page per 100 runs listed); for each of `cap` picks a jobs check, a cancel, and a force-cancel after grace. push mode
    takes less: per run at most a compare and a cancel."""
    listing = len(ACTIVE) + -(-listed // 100)
    calls = 1 + 2 * listing + 3 * cap
    return calls * (interval + latency) + grace


def push(api, sha, own_id=0):
    """v2 only: queued push runs on v2 commits the pushed one descends from. Plain cancel, as before; at most
    MAX_CANCELS."""
    ancestor, n = {}, 0
    for run in sorted(list_runs(api, "push", "v2", NOT_STARTED), key=lambda r: r["id"]):
        if n >= MAX_CANCELS:
            print(f"stopped at {MAX_CANCELS} cancels; the next push sweeps the rest")
            break
        old = run["head_sha"]
        if run["id"] == own_id or old == sha or run.get("head_branch") != "v2":
            continue
        if old not in ancestor:
            # "ahead": the pushed commit is ahead of old, so old is its ancestor and superseded. A run on any commit that
            # is not an ancestor (newer, or off a rewritten history) is left alone.
            ancestor[old] = api.call("GET", f"compare/{old}...{sha}")["status"] == "ahead"
        if ancestor[old]:
            n += post(api, run, "cancel", f"v2 moved on to {sha[:12]}")
    print(f"{n} cancelled for v2 at {sha[:12]}")


def own_path():
    ref = os.environ.get("GITHUB_WORKFLOW_REF", "")  # owner/repo/.github/workflows/x.yml@refs/...
    parts = ref.split("@", 1)[0].split("/", 2)
    return parts[2] if len(parts) == 3 else None


def main(argv):
    repo = os.environ["GITHUB_REPOSITORY"]
    own = int(os.environ.get("GITHUB_RUN_ID", "0"))
    api = Api(repo, os.environ["GITHUB_TOKEN"], os.environ.get("GITHUB_API_URL", "https://api.github.com"),
              float(os.environ.get("CANCEL_STALE_INTERVAL", "0.5")))
    grace = float(os.environ.get("CANCEL_STALE_GRACE", "20"))
    if len(argv) in (5, 6) and argv[1] in ("synchronize", "closed") and (len(argv) == 6) == (argv[1] == "synchronize"):
        number, branch, head_repo = int(argv[2]), argv[3], argv[4]
        if head_repo != repo:
            print(f"skipped #{number}: from the fork {head_repo}, whose pull_request token cannot cancel runs")
            return
        pull_request(api, argv[1], number, branch, head_repo, argv[5] if len(argv) == 6 else None, own, own_path(),
                     grace)
    elif len(argv) == 3 and argv[1] == "push":
        push(api, argv[2], own)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main(sys.argv)
