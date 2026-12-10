#!/usr/bin/env python3
"""The verdict of an "-everywhere" job (ci.yml's ci-everywhere on main; v2's core.yml, app-*.yml and game-*.yml keep
their own copy): every leg of this run, by name, as passed, failed, timed out or did not run.

A timeout is never a failure (the owner's rule, repeated through 2026-12-04): a leg GitHub cancelled at its timeout-minutes is
reported as timed out, by name, with its limit, never as "did not pass". The job fails only when a leg finished on its
own and was red. A leg that timed out or did not run is named in a warning and in the step summary, and the job's
last line says "timed out", so a green mark is never read as "every target passed" when one was not checked.

Usage: everywhere.py NAME LIMIT [NOT_LEGS]
  NAME this job's name, e.g. ci-everywhere; LIMIT the legs' limit, e.g. 2m; NOT_LEGS a comma-separated list of this
  run's jobs that are not checks and are left out (ci.yml's roadmap-publish, which runs on a push to main alone).
Reads GITHUB_TOKEN (actions: read), GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT and GITHUB_API_URL to list
the legs; and RESULTS, the needs' results, which decide alone (unnamed) if the API cannot be read.
"""
import json
import os
import sys
import urllib.request

FAILED, TIMED_OUT, NOT_RUN, PASSED = "failed", "timed out", "did not run", "passed"


def classify(conclusion):
    if conclusion == "success":
        return PASSED
    if conclusion == "failure":
        return FAILED
    if conclusion in ("cancelled", "timed_out"):
        return TIMED_OUT
    return NOT_RUN  # skipped, neutral, action_required, stale, or none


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
        for job in body.get("jobs", []):
            if job["name"].startswith(own):  # this job, whose shown name may carry " (timed out)"
                continue
            if job["name"] in not_legs:
                continue
            legs.append((job["name"], job.get("conclusion") or job.get("status") or "unknown"))
        if len(body.get("jobs", [])) < 100:
            return legs
        page += 1


def main():
    if len(sys.argv) not in (3, 4):
        sys.exit("usage: everywhere.py NAME LIMIT [NOT_LEGS]")
    own, limit = sys.argv[1], sys.argv[2]
    not_legs = {n for n in (sys.argv[3] if len(sys.argv) == 4 else "").split(",") if n}
    results = os.environ.get("RESULTS", "").split()
    try:
        legs = legs_from_api(own, not_legs)
    except Exception as e:  # the API is a convenience for names; RESULTS decides without it
        print(f"::warning::{own}: could not list this run's legs ({e}); judging by the needs' results alone")
        legs = [(f"needed job {i + 1}", r) for i, r in enumerate(results)]
    verdicts = [(name, classify(c), c) for name, c in legs]
    # A leg the API missed still counts: a needed job's own result can only make the verdict worse.
    if any(classify(r) == FAILED for r in results) and not any(v == FAILED for _, v, _ in verdicts):
        verdicts.append(("a needed job", FAILED, "failure"))
    if any(classify(r) == TIMED_OUT for r in results) and not any(v == TIMED_OUT for _, v, _ in verdicts):
        verdicts.append(("a needed job", TIMED_OUT, "cancelled"))

    lines = [f"| leg | verdict |", "|---|---|"]
    for name, v, c in sorted(verdicts):
        shown = f"{v} (limit {limit})" if v == TIMED_OUT else v
        lines.append(f"| {name} | {shown} |")
        print(f"{name}: {shown}")
        if v == FAILED:
            print(f"::error title={own}::{name} failed")
        elif v == TIMED_OUT:
            print(f"::warning title={own}::{name} timed out (limit {limit}); a timeout is not a failure, and this leg was not checked")
        elif v == NOT_RUN:
            print(f"::warning title={own}::{name} did not run ({c})")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(f"### {own}\n\n" + "\n".join(lines) + "\n")

    failed = [n for n, v, _ in verdicts if v == FAILED]
    timed = [n for n, v, _ in verdicts if v == TIMED_OUT]
    unrun = [n for n, v, _ in verdicts if v == NOT_RUN]
    if failed:
        print(f"{own}: failed: {', '.join(failed)}")
        return 1
    if timed or unrun:
        parts = []
        if timed:
            parts.append(f"timed out (limit {limit}): {', '.join(timed)}")
        if unrun:
            parts.append(f"did not run: {', '.join(unrun)}")
        print(f"{own}: no leg failed; {'; '.join(parts)}")
        return 0
    print(f"{own}: every leg passed ({len(verdicts)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
