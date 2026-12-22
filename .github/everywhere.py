#!/usr/bin/env python3
"""The verdict of an "-everywhere" check: every leg of this run by name with its result, never read as passed unless
every leg finished and passed.

A timeout is never a failure (the owner's rule, docs/ci-tiers.md): the verdict is red only when a leg finished on its
own and was red, or when NEEDS is missing or unreadable. A leg that did not finish is named by its true cause and
leaves the check NOT VERIFIED: its title carries a marker, its warnings and summary name each such leg, it is to be
run again, and it is never read as red and never as passed. The causes:
  passed                               finished on its own and green
  failed                               finished on its own and red: the only red; also a leg cancelled or timed out
                                       after one of its steps had already finished red (failed (step "X"; then ...)).
                                       The fleet's job-completed hook ("Complete runner") is not such a step: it fails
                                       a job the fleet's 2-minute rule stopped, so a cut job whose only red step is
                                       "Complete runner" is timed out (or cancelled), never failed
  timed out (limit 2m)                 stopped at its timeout-minutes
  did not run (no runner)              cancelled before any runner took it (a runner lost, or none free); a PUSH_ONLY leg
                                       on push says so with "or superseded by a newer push": its own concurrency group
                                       cancels an older head's leg
  did not run (cancelled before start) a runner took it, but it was cancelled before its first step
  did not run (skipped)                skipped, never started
  cancelled (after 40s)                stopped short of its limit by something else (a newer push, a person)
  did not finish (in_progress)         the run moved on before it ended
  missing                              a needed job that shows no result at all
The title marker, stable and machine-readable (a merge tool refuses a check whose name has " (not verified: "):
  app-ui-kit-everywhere (not verified: 1 timed out at 2m, 2 did not run)
A leg the workflow names in OPTIONAL does not decide the verdict, red or not verified: it is listed as optional with its
result and named in a warning. To excuse a leg, name its needed job's id in OPTIONAL too: a needed job that did not
pass is shown only by a required leg, never by an optional one.
A leg the workflow names in PUSH_ONLY runs on push and on manual dispatch, never on a pull request (docs/ci-tiers.md).
On a pull_request event, such a leg that was skipped (and its needed job, skipped) is listed as
  not run on a pull request (runs on push to v2)
and decides nothing; the verdict's line names every such leg in one clause. Only a skip is excused: a PUSH_ONLY leg that
ran on a pull request is judged as any other leg, so its red is red. On push and dispatch PUSH_ONLY excuses nothing; a
PUSH_ONLY leg cancelled on push is not verified and named "superseded ...; re-run only the newest v2 head", since
re-running an older head's leg would enter its concurrency group and cancel the newest head's.
A leg the workflow names in READY_ONLY runs on a pull request only once it is ready for review (docs/ci-tiers.md): the
macOS and Windows legs, which a draft's pushes do not start. On a pull_request event of a draft (DRAFT is "true"), such
a leg that was skipped (and its needed job, skipped) is listed as
  not run on a draft (runs when ready for review)
and the check is NOT VERIFIED, marker "draft": never passed, since those legs checked nothing, and never red on their
account. It is not "to be run again": a re-run of a draft's run reads the same event and skips them again; the legs run
when the pull request is marked ready for review, and on each push while it is ready.
  core-everywhere (not verified: draft)
  core-everywhere (not verified: draft, 1 timed out at 2m)     a Linux leg was cut as well
Only that skip is excused as draft: a READY_ONLY leg skipped on a ready pull request, on push or on dispatch is
"did not run (skipped)" like any other, a leg READY_ONLY does not name is never called draft, and a READY_ONLY leg that
ran is judged as any other leg. A red leg beside the draft's skips is red.
No workflow names READY_ONLY today: since 2026-12-22 no leg and no -legs job runs on a draft at all, and the verdict job
alone titles a draft's head " (not verified: draft)" (docs/ci-tiers.md, "A draft pull request"). It stays for a
workflow that runs some of its legs on a draft.
A check where no required leg passed (and none is red) is never passed: not verified, marker "no required leg passed".
AREA_RUN=false (the area's <name>-everywhere-paths job: .github/area-changed.py) on a pull request: every leg skipped is
  not run: this pull request changes no path the area builds from
and decides nothing, and a check whose required legs were all so skipped passes, its line saying so with AREA_WHY. Only
a skip is excused; a leg that ran is judged as always. On push and dispatch the paths job always says run.

Two jobs carry it, since a job's title is fixed before it runs: X-everywhere-legs runs this script and gives its
state, marker, verdict and summary as outputs (and is red only when the verdict is red); X-everywhere, the check merge
tools read, takes its title from the marker and is red only when the state is red.

Usage: everywhere.py NAME LIMIT [NOT_LEGS]
  NAME      the check's name, e.g. app-ui-kit-everywhere; this run's jobs whose names start with it are not legs
  LIMIT     the legs' timeout-minutes, e.g. 2m, to tell a timeout from another cancel
  NOT_LEGS  a comma-separated list of this run's jobs that are not checks and are left out (ci.yml's roadmap-publish)
Environment:
  NEEDS     ${{ toJSON(needs) }}: every needed job by id with its result; it decides alone when the API cannot be read
  OPTIONAL  comma-separated leg names (shell patterns, e.g. "app (windows-*)") or needed job ids; unset: none
  PUSH_ONLY comma-separated leg names (shell patterns) and needed job ids of the legs that skip pull requests; unset: none
  READY_ONLY comma-separated leg names (shell patterns) and needed job ids of the legs that skip a draft pull request;
            unset: none. An item PATTERN=NAME shows the leg it matches as NAME: a matrix job skipped by its `if:` is one
            job whose name is its unfilled template, the same template as its workflow's Linux matrix where they share
            one, so "core ($*)=core (macos and ios)" names it by what it would have run ("$*" matches only the
            unfilled template, which starts with "${{"; NAME holds no comma)
  DRAFT     ${{ github.event.pull_request.draft }}: "true" on a draft pull request's run; READY_ONLY acts only then
  GITHUB_EVENT_NAME  the run's event (set by Actions): PUSH_ONLY and READY_ONLY act only on pull_request
  GITHUB_TOKEN (actions: read), GITHUB_REPOSITORY, GITHUB_RUN_ID, GITHUB_RUN_ATTEMPT, GITHUB_API_URL: the run's jobs,
            for each leg's name and cause
  GITHUB_OUTPUT, GITHUB_STEP_SUMMARY: where the outputs and the per-leg table go
The self-test (.github/everywhere_test.py) runs the verdict over planted leg results, without the network.
"""
import fnmatch
import json
import os
import re
import secrets
import sys
import urllib.request
from datetime import datetime

# A row's kind: what it does to the verdict. NOT_ON_PR: a PUSH_ONLY leg skipped on a pull request, as designed.
# DRAFT: a READY_ONLY leg skipped on a draft pull request, as designed; it leaves the check not verified.
PASSED, RED, UNVERIFIED, NOT_ON_PR, DRAFT = "passed", "red", "not verified", "not on a pull request", "draft"
NOT_ON_PR_LABEL = "not run on a pull request (runs on push to v2)"
# NOT_NEEDED: a leg skipped because this pull request changes no path its area builds from (AREA_RUN=false, written
# by the area's <name>-everywhere-paths job from .github/area-changed.py and .github/areas.txt).
NOT_NEEDED = "not needed on this pull request"
NOT_NEEDED_LABEL = "not run: this pull request changes no path the area builds from"
DRAFT_LABEL = "not run on a draft (runs when ready for review)"
# The marker's first cause when a draft's READY_ONLY legs were skipped.
DRAFT_MARKER = "draft"
# The marker when no required leg passed and none is red or not verified.
NOTHING_PASSED = "no required leg passed"
# A PUSH_ONLY leg cancelled on push: its own concurrency group may have cancelled it for a newer v2 head. Re-running
# this head's leg would enter the same group and cancel the newest head's, so only the newest head is re-run.
SUPERSEDED = "superseded by a newer push to v2 (or no runner); re-run only the newest v2 head"
# The step the fleet's job-completed hook shows as (tools/toolkit/assets/fleet/README.md, "CI rules"): it fails a job
# its 2-minute watchdog stopped, after the job's own steps. Its red is the fleet's limit, never a verdict on the code.
FLEET_HOOK_STEP = "Complete runner"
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
    """The name of the first step that finished on its own and red before the cancel, or None. The scan stops at the
    first cancelled step: that is where the cancel (the limit, a newer push, a person) reached the job, and every step
    after it ran in a job already being stopped. Its post steps die with it (the fleet's watchdog kills the job's
    processes, so "Post Run actions/checkout" fails: ci linux, job 157453827781; app-drivers on captain, jobs
    157449812124 and 157443830318), and the fleet's job-completed hook (FLEET_HOOK_STEP) fails a stopped job: neither
    is a verdict on the code. A step red before any cancelled step is: its red stands."""
    for step in job.get("steps") or []:
        conclusion = step.get("conclusion")
        if conclusion == "cancelled":
            return None
        if conclusion == "failure" and step.get("name") != FLEET_HOOK_STEP:
            return step.get("name") or f"step {step.get('number', '?')}"
    return None


def classify_leg(job, limit, limit_s):
    """A job from the API as (label, kind, group)."""
    status, conclusion = job.get("status"), job.get("conclusion")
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


def classify_need(result):
    """A needed job's result (no API) as (label, kind, group)."""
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
        self.excused = [r for r in rows if r["kind"] not in (PASSED, NOT_ON_PR, NOT_NEEDED) and r["optional"]]
        self.not_on_pr = [r for r in rows if r["kind"] == NOT_ON_PR]
        # The READY_ONLY legs a draft skipped: they checked nothing, so the check is not verified (never passed).
        self.draft = [r for r in rows if r["kind"] == DRAFT and not r["optional"]]
        # Nothing checked is never passed: with no red, no required leg that passed leaves the check not verified
        # (every leg PUSH_ONLY and skipped on a pull request, or every leg optional).
        self.not_needed = [r for r in rows if r["kind"] == NOT_NEEDED]
        self.area_why = ""
        # The area untouched: every required leg was skipped by its paths job, on purpose and said so. That is not
        # "nothing passed": nothing was needed (a leg that ran is judged as always).
        untouched = bool(self.not_needed) and all(r["kind"] in (NOT_NEEDED, NOT_ON_PR) for r in rows if not r["optional"])
        self.nothing_passed = (not self.red and not untouched
                               and not any(r["kind"] == PASSED and not r["optional"] for r in rows))

    @property
    def state(self):
        if self.red:
            return "red"
        return "not-verified" if self.unverified or self.draft or self.nothing_passed else "passed"

    @property
    def marker(self):
        parts = [DRAFT_MARKER] if self.draft else []
        counts = {g: sum(1 for r in self.unverified if r["group"] == g) for g in GROUPS}
        for g in GROUPS:
            if counts[g]:
                parts.append(f"{counts[g]} {g}" + (f" at {self.limit}" if g == "timed out" else ""))
        if not self.unverified and self.nothing_passed:
            parts.append(NOTHING_PASSED)
        return MARKER_PREFIX + ", ".join(parts) if parts else ""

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
            again = [r for r in self.unverified if not r.get("superseded")]
            superseded = [r for r in self.unverified if r.get("superseded")]
            said = []
            if again:
                said.append("to be run again: " + ", ".join(f"{r['name']} ({r['label']})" for r in again))
            if superseded:
                said.append(f"{SUPERSEDED}: " + ", ".join(f"{r['name']} ({r['label']})" for r in superseded))
            parts.append(f"{self.marker}, " + "; ".join(said))
        elif self.nothing_passed:
            parts.append(f"{self.marker}: nothing was checked, to be run again")
        elif self.draft:
            parts.append(self.marker)
            if not self.red:  # never "passed": the legs that ran are green, the draft's skipped legs checked nothing
                ran = n - len(self.draft) - len(self.not_on_pr) - len(self.not_needed) - len(self.excused)
                parts.append(f"every {'required ' if self.excused else ''}leg that ran finished green ({ran})")
        if self.excused:
            parts.append("optional, not passed: " + ", ".join(f"{r['name']} ({r['label']})" for r in self.excused))
        if self.draft:
            parts.append(self.draft_line)
        if self.not_on_pr:
            parts.append(self.not_on_pr_line)
        if self.not_needed:
            parts.append(self.not_needed_line)
        if self.state == "passed":
            ran = n - len(self.not_on_pr) - len(self.not_needed)
            if ran == 0:
                head = "no leg needed on this pull request"
            elif self.excused:
                head = f"every required leg passed ({ran - len(self.excused)})"
            elif self.not_on_pr:
                head = f"every leg that ran passed ({ran})"
            else:
                head = f"every leg passed ({n})"
            parts.insert(0, head)
        return f"{self.own}: " + "; ".join(parts)

    @property
    def not_needed_line(self):
        """One plain clause: the legs this pull request did not need, and why."""
        why = f" ({self.area_why})" if self.area_why else ""
        return (f"not run on this pull request, as it changes no path the area builds from{why}: "
                + ", ".join(r["name"] for r in self.not_needed))

    @property
    def not_on_pr_line(self):
        """One plain clause: which legs this pull request did not run, and where they run."""
        if not self.not_on_pr:
            return ""
        return ("not run on a pull request, by design (they run on push to v2 and on manual dispatch): "
                + ", ".join(r["name"] for r in self.not_on_pr))

    @property
    def draft_line(self):
        """One plain clause: which legs this draft did not run, and what starts them."""
        if not self.draft:
            return ""
        return ("not run on a draft pull request, by design (they run when it is marked ready for review, and on each "
                "push while it is ready; a re-run of this run skips them again): "
                + ", ".join(r["name"] for r in self.draft))

    def table(self):
        width = max([len("leg")] + [len(r["name"]) for r in self.rows])
        lines = [f"{'leg'.ljust(width)}  result", f"{'-' * width}  ------"]
        for r in self.rows:
            opt = " (optional)" if r["optional"] and r["kind"] not in (NOT_ON_PR, NOT_NEEDED) else ""
            lines.append(f"{r['name'].ljust(width)}  {r['label']}{opt}")
        return lines

    def markdown(self):
        lines = [f"### {self.title}", ""]
        if self.draft:
            lines += [self.draft_line[0].upper() + self.draft_line[1:] + ".", ""]
        if self.not_on_pr:
            lines += [self.not_on_pr_line[0].upper() + self.not_on_pr_line[1:] + ".", ""]
        if self.not_needed:
            lines += [self.not_needed_line[0].upper() + self.not_needed_line[1:] + ".", ""]
        lines += ["| leg | result | required |", "|---|---|---|"]
        for r in self.rows:
            need = ("on push" if r["kind"] == NOT_ON_PR else "not needed" if r["kind"] == NOT_NEEDED
                    else "optional" if r["optional"] else "when ready" if r["kind"] == DRAFT else "required")
            lines.append(f"| {r['name']} | {r['label']} | {need} |")
        return "\n".join(lines + ["", self.line, ""])


def shown(name):
    """A leg's name as the table shows it: a matrix job skipped by its `if:` is one job whose name keeps its matrix
    expression unfilled (app-store (windows-${{ matrix.compiler }})); it is shown with * in its place."""
    return re.sub(r"\$\{\{.*?\}\}", "*", name)


def push_only(name, cls, patterns, event):
    """A PUSH_ONLY leg's row as (label, kind, group, superseded): skipped on a pull request, it is NOT_ON_PR;
    cancelled on push (before a runner, before its first step, or midway), the cause may be a newer push, and it is
    marked superseded. Any other result is left as it is, so a red leg that ran is red."""
    label, kind, group = cls
    if not is_optional(name, patterns):
        return label, kind, group, False
    if event == "pull_request" and label == "did not run (skipped)":
        return NOT_ON_PR_LABEL, NOT_ON_PR, None, False
    if event == "push" and kind == UNVERIFIED and (group == "cancelled" or (group == "did not run"
                                                                           and label != "did not run (skipped)")):
        if label == "did not run (no runner)":
            label = "did not run (no runner, or superseded by a newer push)"
        return label, kind, group, True
    return label, kind, group, False


def ready_only(name, cls, items, event, draft):
    """A READY_ONLY leg's row as (label, kind, group, shown name or None): skipped on a draft pull request's run, it is
    DRAFT, shown by its item's NAME when the item is PATTERN=NAME. Any other result, a ready pull request, a push and a
    dispatch are left as they are: there a skip is "did not run (skipped)", and a leg that ran is judged."""
    label, kind, group = cls
    if event == "pull_request" and draft and label == "did not run (skipped)":
        for item in items:
            pattern, _, alias = item.partition("=")
            if fnmatch.fnmatchcase(name, pattern.strip()):
                return DRAFT_LABEL, DRAFT, None, alias.strip() or None
    return label, kind, group, None


def judge(own, limit, needs, legs, optional, push_only_patterns=(), event=None, ready_only_items=(), draft=False,
          area_run=None, area_why=""):
    """The verdict, pure: needs {id: {"result": ...}}, legs the API's jobs (None when it could not be read), optional
    patterns, PUSH_ONLY patterns, the run's event (GITHUB_EVENT_NAME), READY_ONLY items (PATTERN or PATTERN=NAME) and
    whether the run is a draft pull request's (DRAFT)."""
    limit_s = limit_seconds(limit)
    notes, rows = [], []
    push_only_patterns = list(push_only_patterns)
    ready_only_items = list(ready_only_items)

    area_skip = event == "pull_request" and area_run == "false"

    def excused(name, cls):
        """(label, kind, group, superseded, shown name or None): the area's paths first (AREA_RUN=false on a pull
        request: every skipped leg was skipped because nothing it builds from changed, a draft's macOS and Windows
        legs too, so it reads NOT_NEEDED, never DRAFT), then PUSH_ONLY (such a leg never runs on a pull request, draft
        or ready), then READY_ONLY."""
        if area_skip and cls[0] == "did not run (skipped)":
            return NOT_NEEDED_LABEL, NOT_NEEDED, None, False, None
        label, kind, group, superseded = push_only(name, cls, push_only_patterns, event)
        label, kind, group, alias = ready_only(name, (label, kind, group), ready_only_items, event, draft)
        return label, kind, group, superseded, alias

    def row(name, cls, opt):
        label, kind, group, superseded, alias = excused(name, cls)
        rows.append({"name": alias or shown(name), "raw": name, "label": label, "kind": kind, "group": group,
                     "optional": opt, "superseded": superseded})

    if legs is not None and not legs and needs:
        notes.append("the run's job list names no leg; judging by the needed jobs alone")
        legs = None
    if legs is None:
        for nid, need in sorted(needs.items()):
            row(nid, classify_need((need or {}).get("result")), is_optional(nid, optional))
    else:
        for job in legs:
            row(job["name"], classify_leg(job, limit, limit_s), is_optional(job["name"], optional))
        # A needed job that did not pass must show as a leg that did not pass; a leg the list missed is named by its
        # job id, so it still counts.
        # A needed job whose result is not verified (cancelled, skipped) is already shown by a leg that did not pass,
        # red or not verified: a cancelled job whose step finished red is a red leg, and the marker must not name it
        # a second time as not verified. A required needed job is shown only by a required leg: an optional leg
        # decides nothing, so it never stands in for one.
        # A PUSH_ONLY needed job skipped on a pull request is shown by its NOT_ON_PR leg, and a READY_ONLY needed job
        # skipped on a draft by its DRAFT leg. A needed job READY_ONLY does not name, skipped beside them, is no such
        # leg's: it gets a row of its own, "did not run (skipped)".
        required_kinds = {r["kind"] for r in rows if not r["optional"]}
        all_kinds = {r["kind"] for r in rows}
        for nid, need in sorted(needs.items()):
            cls = excused(nid, classify_need((need or {}).get("result")))[:3]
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
    for p in (push_only_patterns if legs is not None else []):  # leg names are unknown without the job list
        if not any(fnmatch.fnmatchcase(r["name"], p) for r in rows) and p not in needs:
            notes.append(f"PUSH_ONLY names {p!r}, which matches no leg of this run")
    # On a draft every READY_ONLY leg is skipped and so is in the job list under the name its item gives; on a ready
    # pull request, a push or a dispatch those legs run under their filled-in names, which the items need not match.
    for item in (ready_only_items if legs is not None and event == "pull_request" and draft else []):
        p = item.partition("=")[0].strip()
        if not any(fnmatch.fnmatchcase(r["raw"], p) for r in rows) and p not in needs:
            notes.append(f"READY_ONLY names {p!r}, which matches no leg of this draft's run")
    rows.sort(key=lambda r: r["name"])
    v = Verdict(own, limit, rows, notes)
    v.area_why = area_why if area_skip else ""
    return v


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
    push_only_patterns = [p.strip() for p in os.environ.get("PUSH_ONLY", "").split(",") if p.strip()]
    ready_only_items = [p.strip() for p in os.environ.get("READY_ONLY", "").split(",") if p.strip()]
    draft = os.environ.get("DRAFT", "").strip().lower() == "true"
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    area_run, area_why = os.environ.get("AREA_RUN", ""), os.environ.get("AREA_WHY", "")
    try:
        legs = legs_from_api(own, not_legs)
    except Exception as e:  # the API gives names and causes; the needed jobs' results decide without it
        print(f"::warning title={own}::could not list this run's legs ({e}); judging by the needed jobs alone")
        legs = None
    v = judge(own, limit, needs, legs, optional, push_only_patterns, event, ready_only_items, draft, area_run, area_why)
    for note in v.notes:
        print(f"::warning title={own}::{note}")
    print("\n".join(v.table()))
    for r in v.red:
        print(f"::error title={own}::{r['name']} failed")
    for r in v.unverified:
        then = SUPERSEDED if r.get("superseded") else "not verified, to be run again"
        print(f"::warning title={v.title}::{r['name']}: {r['label']}; {then} (never read as red, never as passed)")
    if v.nothing_passed and not v.unverified:
        print(f"::warning title={v.title}::no required leg passed: nothing was checked, to be run again "
              "(never read as passed)")
    for r in v.excused:
        print(f"::warning title={own}::{r['name']}: {r['label']} (optional, so it does not decide {own})")
    if v.not_needed:
        print(f"::notice title={own}::{v.not_needed_line}")
    if v.draft:
        print(f"::notice title={v.title}::{v.draft_line}")
    if v.not_on_pr:
        print(f"::notice title={own}::{v.not_on_pr_line}")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(v.markdown())
    write_outputs({"state": v.state, "marker": v.marker, "verdict": v.line, "summary": v.markdown()})
    print(v.line)
    return 1 if v.red else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
