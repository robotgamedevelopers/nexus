#!/usr/bin/env python3
"""The verdict of an "-everywhere" job: it stands for "every leg of this run finished and passed", and passes only then.

Every leg is listed by name with its result, in the log and in the step summary:
  passed                    finished on its own and green
  failed                    finished on its own and red
  timed out (limit 2m)      stopped at its timeout-minutes
  never got a runner        cancelled before any runner took it (a runner lost, or none free)
  cancelled                 stopped by something else (a newer push, a person, a runner gone mid-job)
  skipped, did not finish   it never ran, or the run moved on before it ended
  missing                   a needed job the run's job list does not show at all
A leg that is not passed fails the verdict, whatever the cause; the cause is named, so a timeout reads as a timeout and
never as "failed". The one exception is a leg the workflow marks optional, by name, in OPTIONAL: it is listed as
optional with its result, named in a warning when it did not pass, and does not decide the verdict.

Usage: everywhere.py NAME LIMIT [NOT_LEGS]
  NAME      this job's name, e.g. app-ui-kit-everywhere
  LIMIT     the legs' timeout-minutes, e.g. 2m, to tell a timeout from another cancel
  NOT_LEGS  a comma-separated list of this run's jobs that are not checks and are left out (ci.yml's roadmap-publish)
Environment:
  NEEDS     ${{ toJSON(needs) }}: every needed job by id with its result; it decides alone when the API cannot be read
  OPTIONAL  comma-separated leg names (shell patterns, e.g. "app (windows-*)") or needed job ids that may not pass;
            empty or unset (the default): every leg is required
  GITHUB_TOKEN (actions: read), GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT, GITHUB_API_URL: the run's jobs,
            for each leg's name and cause
The self-test (.github/everywhere_test.py) runs the verdict over planted leg results, without the network.
"""
import fnmatch
import json
import os
import sys
import urllib.request
from datetime import datetime

PASSED = "passed"


def limit_seconds(limit):
    units = {"s": 1, "m": 60, "h": 3600}
    if limit and limit[-1] in units and limit[:-1].isdigit():
        return int(limit[:-1]) * units[limit[-1]]
    if limit.isdigit():
        return int(limit) * 60
    raise ValueError(f"LIMIT {limit!r} is not a duration such as 2m")


def _seconds(start, end):
    try:
        a = datetime.fromisoformat(start.replace("Z", "+00:00"))
        b = datetime.fromisoformat(end.replace("Z", "+00:00"))
        return (b - a).total_seconds()
    except (AttributeError, ValueError):
        return None


def classify_leg(job, limit, limit_s):
    """A job from the API (name, status, conclusion, runner_name, started_at, completed_at) as its result."""
    status, conclusion = job.get("status"), job.get("conclusion")
    if status != "completed" or not conclusion:
        return f"did not finish ({status or 'unknown'})"
    if conclusion == "success":
        return PASSED
    if conclusion == "failure":
        return "failed"
    if conclusion == "timed_out":
        return f"timed out (limit {limit})"
    if conclusion == "cancelled":
        if not job.get("runner_name"):
            return "never got a runner"
        took = _seconds(job.get("started_at"), job.get("completed_at"))
        if took is not None and took >= limit_s - 5:
            return f"timed out (limit {limit})"
        return "cancelled"
    return conclusion  # skipped, neutral, action_required, stale, startup_failure


def classify_need(result):
    return {"success": PASSED, "failure": "failed", "cancelled": "cancelled", "skipped": "skipped"}.get(
        result or "", result or "missing")


def is_optional(name, patterns):
    return any(fnmatch.fnmatchcase(name, p) for p in patterns)


def judge(own, limit, needs, legs, optional):
    """The verdict, pure: needs {id: {"result": ...}}, legs the API's jobs (None when it could not be read), optional
    patterns. Returns (rows, failing, excused, notes): rows [(leg, result, optional)], failing the required legs that
    did not pass, excused the optional ones that did not pass, notes warnings to print."""
    limit_s = limit_seconds(limit)
    notes, rows = [], []
    if legs is not None and not legs and needs:
        notes.append("the run's job list names no leg; judging by the needed jobs alone")
        legs = None
    if legs is None:
        for nid, need in sorted(needs.items()):
            rows.append((nid, classify_need((need or {}).get("result")), is_optional(nid, optional)))
    else:
        for job in legs:
            rows.append((job["name"], classify_leg(job, limit, limit_s), is_optional(job["name"], optional)))
        # A needed job that did not pass must show as a leg that did not pass. A leg the list missed (it can only
        # make the verdict worse) is named by its job id.
        unpassed_legs = any(r != PASSED for _, r, _ in rows)
        for nid, need in sorted(needs.items()):
            result = classify_need((need or {}).get("result"))
            if result != PASSED and not unpassed_legs:
                rows.append((f"{nid} (needed job; no leg of it listed)", result, is_optional(nid, optional)))
    if not needs:
        rows.append(("(no needed job)", "missing", False))
    for p in optional:
        if not any(fnmatch.fnmatchcase(n, p) for n, _, _ in rows) and p not in needs:
            notes.append(f"OPTIONAL names {p!r}, which matches no leg of this run")
    rows.sort()
    failing = [(n, r) for n, r, o in rows if r != PASSED and not o]
    excused = [(n, r) for n, r, o in rows if r != PASSED and o]
    return rows, failing, excused, notes


def table(rows):
    width = max([len("leg")] + [len(n) for n, _, _ in rows])
    lines = [f"{'leg'.ljust(width)}  result", f"{'-' * width}  ------"]
    for n, r, o in rows:
        lines.append(f"{n.ljust(width)}  {r}{' (optional)' if o else ''}")
    return lines


def markdown(own, rows, verdict):
    lines = [f"### {own}", "", "| leg | result | required |", "|---|---|---|"]
    for n, r, o in rows:
        lines.append(f"| {n} | {r} | {'optional' if o else 'required'} |")
    return "\n".join(lines + ["", verdict, ""])


def verdict_line(own, rows, failing, excused):
    if failing:
        by = {}
        for n, r in failing:
            by.setdefault(r, []).append(n)
        parts = "; ".join(f"{r}: {', '.join(ns)}" for r, ns in sorted(by.items()))
        return f"{own}: not every leg passed ({len(failing)} of {len(rows)}): {parts}"
    if excused:
        names = ", ".join(f"{n} ({r})" for n, r in excused)
        return f"{own}: every required leg passed ({len(rows) - len(excused)}); optional, not passed: {names}"
    return f"{own}: every leg passed ({len(rows)})"


def legs_from_api(own, not_legs):
    api = os.environ.get("GITHUB_API_URL", "https://api.github.com")
    repo, run, attempt = os.environ["GITHUB_REPOSITORY"], os.environ["GITHUB_RUN_ID"], os.environ.get("GITHUB_RUN_ATTEMPT", "1")
    legs, page = [], 1
    while True:
        url = f"{api}/repos/{repo}/actions/runs/{run}/attempts/{attempt}/jobs?per_page=100&page={page}"
        req = urllib.request.Request(url, headers={
            "Authorization": f"Bearer {os.environ['GITHUB_TOKEN']}",
            "Accept": "application/vnd.github+json",
        })
        with urllib.request.urlopen(req, timeout=20) as r:
            body = json.load(r)
        jobs = body.get("jobs", [])
        for job in jobs:
            if job["name"] == own or job["name"].startswith(own + " (") or job["name"] in not_legs:
                continue
            legs.append(job)
        if len(jobs) < 100:
            return legs
        page += 1


def main(argv):
    if len(argv) not in (3, 4):
        sys.exit("usage: everywhere.py NAME LIMIT [NOT_LEGS]")
    own, limit = argv[1], argv[2]
    not_legs = {n for n in (argv[3] if len(argv) == 4 else "").split(",") if n}
    try:
        needs = json.loads(os.environ["NEEDS"])
        if not isinstance(needs, dict):
            raise ValueError("not an object")
    except (KeyError, ValueError) as e:
        print(f"::error title={own}::NEEDS (the workflow's toJSON(needs)) is missing or unreadable ({e})")
        return 1
    optional = [p.strip() for p in os.environ.get("OPTIONAL", "").split(",") if p.strip()]
    try:
        legs = legs_from_api(own, not_legs)
    except Exception as e:  # the API gives names and causes; the needed jobs' results decide without it
        print(f"::warning title={own}::could not list this run's legs ({e}); judging by the needed jobs alone")
        legs = None
    rows, failing, excused, notes = judge(own, limit, needs, legs, optional)
    verdict = verdict_line(own, rows, failing, excused)
    for note in notes:
        print(f"::warning title={own}::{note}")
    print("\n".join(table(rows)))
    for n, r in failing:
        print(f"::error title={own}::{n}: {r}")
    for n, r in excused:
        print(f"::warning title={own}::{n}: {r} (optional, so it does not decide {own})")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(markdown(own, rows, verdict))
    print(verdict)
    return 1 if failing else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
