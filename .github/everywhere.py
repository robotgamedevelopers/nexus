#!/usr/bin/env python3
"""The verdict of an "-everywhere" check: every leg of this run by name with its result, never read as passed unless
every leg finished and passed.

A timeout is never a failure (the owner's rule, docs/ci-tiers.md): the verdict is red only when a leg finished on its
own and was red, or when NEEDS is missing or unreadable. A leg that did not finish is named by its true cause and
leaves the check NOT VERIFIED: its title carries a marker, its warnings and summary name each such leg, it is to be
run again, and it is never read as red and never as passed. The causes:
  passed                               finished on its own and green
  failed                               finished on its own and red: the only red; also a leg cancelled or timed out
                                       after one of its steps had already finished red (failed (step "X"; then ...))
  timed out (limit 2m)                 stopped at its timeout-minutes
  did not run (no runner)              cancelled before any runner took it (a runner lost, or none free)
  did not run (cancelled before start) a runner took it, but it was cancelled before its first step
  did not run (skipped)                skipped, never started
  not needed (UNCHANGED's reason)      skipped because the change-detect gate (.github/changes.py) found nothing
                                       this workflow builds changed: passed, since there is nothing of the change for
                                       it to check; only with UNCHANGED set, and only for a leg that was skipped
  cancelled (after 40s)                stopped short of its limit by something else (a newer push, a person)
  did not finish (in_progress)         the run moved on before it ended
  missing                              a needed job that shows no result at all
The title marker, stable and machine-readable (a merge tool refuses a check whose name has " (not verified: "):
  app-ui-kit-everywhere (not verified: 1 timed out at 2m, 2 did not run)
A leg the workflow names in OPTIONAL does not decide the verdict, red or not verified: it is listed as optional with its
result and named in a warning. To excuse a leg, name its needed job's id in OPTIONAL too: a needed job that did not
pass is shown only by a required leg, never by an optional one.

Two jobs carry it, since a job's title is fixed before it runs: X-everywhere-legs runs this script and gives its
state, marker, verdict and summary as outputs (and is red only when the verdict is red); X-everywhere, the check merge
tools read, takes its title from the marker and is red only when the state is red.

Usage: everywhere.py NAME LIMIT [NOT_LEGS]
  NAME      the check's name, e.g. app-ui-kit-everywhere; this run's jobs whose names start with it are not legs
  LIMIT     the legs' timeout-minutes, e.g. 2m, to tell a timeout from another cancel
  NOT_LEGS  a comma-separated list of this run's jobs that are not checks and are left out (ci.yml's roadmap-publish)
Environment:
  NEEDS     ${{ toJSON(needs) }}: every needed job by id with its result; it decides alone when the API cannot be read
  UNCHANGED the gate's reason when it found this workflow's layers unchanged (its `changes` job's `reason` output
            when `run` is false); empty or unset: none. A skipped leg is then "not needed", a pass; a leg that ran
            is judged as ever, and a failed or missing gate leaves it empty, so its skipped legs stay not verified
  OPTIONAL  comma-separated leg names (shell patterns, e.g. "app (windows-*)") or needed job ids; unset: none
  GITHUB_TOKEN (actions: read), GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT, GITHUB_API_URL: the run's jobs,
            for each leg's name and cause
  GITHUB_OUTPUT, GITHUB_STEP_SUMMARY: where the outputs and the per-leg table go
The self-test (.github/everywhere_test.py) runs the verdict over planted leg results, without the network.
"""
import fnmatch
import json
import os
import secrets
import sys
import urllib.request
from datetime import datetime

# A row's kind: what it does to the verdict.
PASSED, RED, UNVERIFIED = "passed", "red", "not verified"
# The marker's groups, in the order the marker names them.
GROUPS = ("timed out", "did not run", "cancelled", "did not finish", "missing")
MARKER_PREFIX = "not verified: "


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


def red_step(job):
    """The name of the first step that finished on its own and red, or None. A killed job's steps report success or
    cancelled, never failure, so a failed step is a verdict the code earned before the cancel."""
    for step in job.get("steps") or []:
        if step.get("conclusion") == "failure":
            return step.get("name") or f"step {step.get('number', '?')}"
    return None


def classify_leg(job, limit, limit_s, unchanged=""):
    """A job from the API as (label, kind, group)."""
    status, conclusion = job.get("status"), job.get("conclusion")
    if unchanged and status == "completed" and conclusion == "skipped":
        return f"not needed ({unchanged})", PASSED, None
    if status != "completed" or not conclusion:
        return f"did not finish ({status or 'unknown'})", UNVERIFIED, "did not finish"
    if conclusion == "success":
        return PASSED, PASSED, None
    if conclusion == "failure":
        return "failed", RED, None
    if conclusion in ("cancelled", "timed_out"):
        step = red_step(job)
        if step is not None:  # a step finished red, then the job was stopped: red, never "timed out"
            took = _seconds(job.get("started_at"), job.get("completed_at"))
            at_limit = conclusion == "timed_out" or (took is not None and took >= limit_s - 5)
            then = "then timed out" if conclusion == "timed_out" else ("then cancelled at the limit" if at_limit
                                                                       else "then cancelled")
            return f'failed (step "{step}"; {then})', RED, None
    if conclusion == "timed_out":
        return f"timed out (limit {limit})", UNVERIFIED, "timed out"
    if conclusion == "skipped":
        return "did not run (skipped)", UNVERIFIED, "did not run"
    if conclusion == "cancelled":
        if not job.get("runner_name"):
            return "did not run (no runner)", UNVERIFIED, "did not run"
        if not job.get("steps"):
            return "did not run (cancelled before start)", UNVERIFIED, "did not run"
        took = _seconds(job.get("started_at"), job.get("completed_at"))
        if took is not None and took >= limit_s - 5:
            return f"timed out (limit {limit})", UNVERIFIED, "timed out"
        return (f"cancelled (after {int(took)}s)" if took is not None else "cancelled"), UNVERIFIED, "cancelled"
    # neutral, action_required, stale, startup_failure: it did not finish a check of the code
    return f"did not finish ({conclusion})", UNVERIFIED, "did not finish"


def classify_need(result, unchanged=""):
    """A needed job's result (no API) as (label, kind, group)."""
    if unchanged and result == "skipped":
        return f"not needed ({unchanged})", PASSED, None
    if result == "success":
        return PASSED, PASSED, None
    if result == "failure":
        return "failed", RED, None
    if result == "cancelled":  # a timeout, a lost runner or a cancel: without the API, not told apart
        return "cancelled (timed out, no runner or cancelled)", UNVERIFIED, "cancelled"
    if result == "skipped":
        return "did not run (skipped)", UNVERIFIED, "did not run"
    if not result:
        return "missing", UNVERIFIED, "missing"
    return f"did not finish ({result})", UNVERIFIED, "did not finish"


def is_optional(name, patterns):
    return any(fnmatch.fnmatchcase(name, p) for p in patterns)


class Verdict:
    def __init__(self, own, limit, rows, notes):
        self.own, self.limit, self.rows, self.notes = own, limit, rows, notes
        self.red = [r for r in rows if r["kind"] == RED and not r["optional"]]
        self.unverified = [r for r in rows if r["kind"] == UNVERIFIED and not r["optional"]]
        self.excused = [r for r in rows if r["kind"] != PASSED and r["optional"]]

    @property
    def state(self):
        return "red" if self.red else ("not-verified" if self.unverified else "passed")

    @property
    def marker(self):
        if not self.unverified:
            return ""
        counts = {g: sum(1 for r in self.unverified if r["group"] == g) for g in GROUPS}
        parts = []
        for g in GROUPS:
            if counts[g]:
                parts.append(f"{counts[g]} {g}" + (f" at {self.limit}" if g == "timed out" else ""))
        return MARKER_PREFIX + ", ".join(parts)

    @property
    def title(self):
        return f"{self.own} ({self.marker})" if self.marker else self.own

    @property
    def line(self):
        n = len(self.rows)
        parts = []
        if self.red:
            parts.append(f"red: failed: {', '.join(r['name'] for r in self.red)}")
        if self.unverified:
            parts.append(f"{self.marker}, to be run again: " + ", ".join(f"{r['name']} ({r['label']})" for r in self.unverified))
        if self.excused:
            parts.append("optional, not passed: " + ", ".join(f"{r['name']} ({r['label']})" for r in self.excused))
        if not self.red and not self.unverified:
            head = f"every leg passed ({n})" if not self.excused else f"every required leg passed ({n - len(self.excused)})"
            idle = sum(1 for r in self.rows if r["label"].startswith("not needed ("))
            if idle:
                head += f", {idle} not needed by this change"
            parts.insert(0, head)
        return f"{self.own}: " + "; ".join(parts)

    def table(self):
        width = max([len("leg")] + [len(r["name"]) for r in self.rows])
        lines = [f"{'leg'.ljust(width)}  result", f"{'-' * width}  ------"]
        for r in self.rows:
            lines.append(f"{r['name'].ljust(width)}  {r['label']}{' (optional)' if r['optional'] else ''}")
        return lines

    def markdown(self):
        lines = [f"### {self.title}", "", "| leg | result | required |", "|---|---|---|"]
        for r in self.rows:
            lines.append(f"| {r['name']} | {r['label']} | {'optional' if r['optional'] else 'required'} |")
        return "\n".join(lines + ["", self.line, ""])


def judge(own, limit, needs, legs, optional, unchanged=""):
    """The verdict, pure: needs {id: {"result": ...}}, legs the API's jobs (None when it could not be read), optional
    patterns, unchanged the gate's reason when it skipped this workflow's legs (empty: it did not)."""
    limit_s = limit_seconds(limit)
    notes, rows = [], []

    def row(name, cls, opt):
        label, kind, group = cls
        rows.append({"name": name, "label": label, "kind": kind, "group": group, "optional": opt})

    if legs is not None and not legs and needs:
        notes.append("the run's job list names no leg; judging by the needed jobs alone")
        legs = None
    if legs is None:
        for nid, need in sorted(needs.items()):
            row(nid, classify_need((need or {}).get("result"), unchanged), is_optional(nid, optional))
    else:
        for job in legs:
            row(job["name"], classify_leg(job, limit, limit_s, unchanged), is_optional(job["name"], optional))
        # A needed job that did not pass must show as a leg that did not pass; a leg the list missed is named by its
        # job id, so it still counts.
        # A needed job whose result is not verified (cancelled, skipped) is already shown by a leg that did not pass,
        # red or not verified: a cancelled job whose step finished red is a red leg, and the marker must not name it
        # a second time as not verified. A required needed job is shown only by a required leg: an optional leg
        # decides nothing, so it never stands in for one.
        required_kinds = {r["kind"] for r in rows if not r["optional"]}
        all_kinds = {r["kind"] for r in rows}
        for nid, need in sorted(needs.items()):
            cls = classify_need((need or {}).get("result"), unchanged)
            opt = is_optional(nid, optional)
            kinds = all_kinds if opt else required_kinds
            if cls[1] == PASSED or cls[1] in kinds:
                continue
            if cls[1] == UNVERIFIED and RED in kinds:
                continue
            row(f"{nid} (needed job; no leg of it listed)", cls, opt)
    if not needs:
        row("(no needed job)", ("missing", UNVERIFIED, "missing"), False)
    for p in optional:
        if not any(fnmatch.fnmatchcase(r["name"], p) for r in rows) and p not in needs:
            notes.append(f"OPTIONAL names {p!r}, which matches no leg of this run")
    rows.sort(key=lambda r: r["name"])
    return Verdict(own, limit, rows, notes)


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
            if job["name"].startswith(own) or job["name"] in not_legs:  # the verdict's own jobs, and non-checks
                continue
            legs.append(job)
        if len(jobs) < 100:
            return legs
        page += 1


def write_outputs(values):
    path = os.environ.get("GITHUB_OUTPUT")
    if not path:
        return
    with open(path, "a") as f:
        for k, v in values.items():
            delim = f"EOF_{secrets.token_hex(8)}"
            f.write(f"{k}<<{delim}\n{v}\n{delim}\n")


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
        line = f"{own}: red: NEEDS (the workflow's toJSON(needs)) is missing or unreadable ({e})"
        print(f"::error title={own}::{line}")
        write_outputs({"state": "red", "marker": "", "verdict": line, "summary": f"### {own}\n\n{line}\n"})
        return 1
    optional = [p.strip() for p in os.environ.get("OPTIONAL", "").split(",") if p.strip()]
    try:
        legs = legs_from_api(own, not_legs)
    except Exception as e:  # the API gives names and causes; the needed jobs' results decide without it
        print(f"::warning title={own}::could not list this run's legs ({e}); judging by the needed jobs alone")
        legs = None
    unchanged = os.environ.get("UNCHANGED", "").strip()
    v = judge(own, limit, needs, legs, optional, unchanged)
    for note in v.notes:
        print(f"::warning title={own}::{note}")
    print("\n".join(v.table()))
    for r in v.red:
        print(f"::error title={own}::{r['name']} failed")
    for r in v.unverified:
        print(f"::warning title={v.title}::{r['name']}: {r['label']}; not verified, to be run again "
              "(never read as red, never as passed)")
    for r in v.excused:
        print(f"::warning title={own}::{r['name']}: {r['label']} (optional, so it does not decide {own})")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(v.markdown())
    write_outputs({"state": v.state, "marker": v.marker, "verdict": v.line, "summary": v.markdown()})
    print(v.line)
    return 1 if v.red else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
