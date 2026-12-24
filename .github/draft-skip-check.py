#!/usr/bin/env python3
"""No leg runs on a draft pull request (docs/ci-tiers.md, "A draft pull request"): this refuses a workflow that would
start one, or that would leave a draft without its "not verified: draft" verdict.

A workflow is in scope when its `on:` has pull_request with any of the types that start a run on a pushed head
(opened, synchronize, reopened; no `types:` at all means those three). cancel-stale.yml's
`types: [closed, ready_for_review]` is not.
In each workflow in scope:
  - pull_request's types are exactly [opened, synchronize, reopened, ready_for_review]: GitHub starts no run when a draft
    is marked ready for review unless ready_for_review is listed, and that run is the one that runs the legs.
  - Every job but the verdict (a job whose id ends in -everywhere) has an `if:` that is false on a draft's run: one of
    its top-level `&&` terms is the draft rule
        github.event_name != 'pull_request' || github.event.pull_request.draft == false
    or says the job runs on push or dispatch only (github.event_name == 'push', github.event_name ==
    'workflow_dispatch', or the two joined by ||). A term inside a top-level `||` proves nothing and is not read.
    The -everywhere-legs job is such a job too: on a draft there is nothing for it to judge.
  - The verdict job (id ending in -everywhere) has no draft rule in its `if:`, so it runs on a draft, and its name
    gives " (not verified: draft)" on a draft (it reads github.event.pull_request.draft): a draft's head is never
    read as passed, and never as red.

  python3 -I .github/draft-skip-check.py [ROOT]    checks ROOT/.github/workflows (ROOT defaults to the repository)
  python3 -I .github/draft-skip-check.py --selftest
      the planted workflows of tests/ci/draft-skip: each good-*.yml passes, and each bad-*.yml is refused with the
      reason its "# expect:" line names; it fails when it read no case of either kind.
Line-based, stdlib only (no YAML module on every runner): it reads the shape every workflow here has (jobs at two
spaces, a job's if: and name: at four, a `>-` name on the lines below it).
"""
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..")
CASES = os.path.join(ROOT, "tests", "ci", "draft-skip")

TYPES = ["opened", "synchronize", "reopened", "ready_for_review"]
STARTS_A_HEAD = {"opened", "synchronize", "reopened"}
DRAFT_RULE = "github.event_name != 'pull_request' || github.event.pull_request.draft == false"
NOT_ON_A_PULL_REQUEST = {
    "github.event_name == 'push'",
    "github.event_name == 'workflow_dispatch'",
    "github.event_name == 'push' || github.event_name == 'workflow_dispatch'",
    "github.event_name == 'workflow_dispatch' || github.event_name == 'push'",
}


def norm(expr):
    expr = expr.strip()
    m = re.fullmatch(r"\$\{\{(.*)\}\}", expr, re.S)
    if m:
        expr = m.group(1)
    return re.sub(r"\s+", " ", expr).strip()


def split_top(expr, op):
    """expr split at op where no parenthesis is open and outside quotes."""
    parts, depth, quote, start, i = [], 0, False, 0, 0
    while i < len(expr):
        c = expr[i]
        if c == "'":
            quote = not quote
        elif not quote and c == "(":
            depth += 1
        elif not quote and c == ")":
            depth -= 1
        elif not quote and depth == 0 and expr.startswith(op, i):
            parts.append(expr[start:i])
            i += len(op)
            start = i
            continue
        i += 1
    parts.append(expr[start:])
    return [p.strip() for p in parts]


def unwrap(term):
    """term without the parentheses that enclose all of it."""
    while term.startswith("(") and term.endswith(")"):
        depth = 0
        for i, c in enumerate(term):
            depth += c == "("
            depth -= c == ")"
            if depth == 0 and i < len(term) - 1:
                return term
        term = term[1:-1].strip()
    return term


def skips_a_draft(expr):
    """Whether the job's if: is false on a draft pull request's run, by one of its top-level && terms."""
    if not expr:
        return False
    expr = norm(expr)
    if len(split_top(expr, "||")) > 1 and len(split_top(expr, "&&")) == 1:
        terms = [expr]  # the whole if: is one || term: it may be the rule itself
    else:
        if len(split_top(expr, "||")) > 1:
            return False  # a top-level ||: no && term decides it
        terms = split_top(expr, "&&")
    return any(unwrap(t) == DRAFT_RULE or unwrap(t) in NOT_ON_A_PULL_REQUEST for t in terms)


def has_draft_rule(expr):
    return bool(expr) and DRAFT_RULE in norm(expr)


def block(lines, start, indent):
    """The lines after lines[start] indented deeper than indent (blank and comment lines kept)."""
    out = []
    for line in lines[start + 1:]:
        if line.strip() and not line.lstrip().startswith("#") and len(line) - len(line.lstrip()) <= indent:
            break
        out.append(line)
    return out


def top_key(lines, key):
    for i, line in enumerate(lines):
        if re.match(rf"^{re.escape(key)}:\s*(#.*)?$", line) or (key == "on" and re.match(r"^['\"]?on['\"]?:\s*$", line)):
            return block(lines, i, 0)
    return None


def pull_request_types(on_block):
    """None when pull_request is not a trigger; else its types (the defaults when none are listed)."""
    for i, line in enumerate(on_block):
        if re.match(r"^  pull_request:\s*(#.*)?$", line):
            for sub in block(on_block, i, 2):
                m = re.match(r"^\s+types:\s*\[(.*)\]\s*(#.*)?$", sub)
                if m:
                    return [t.strip().strip("'\"") for t in m.group(1).split(",") if t.strip()]
                if re.match(r"^\s+types:", sub):
                    return ["<unread: types not on one line>"]
            return ["opened", "synchronize", "reopened"]
        if re.match(r"^  pull_request:\s*\S", line):
            return ["<unread: pull_request on one line>"]
    return None


def jobs(jobs_block):
    """{job id: {"if": text or None, "name": text}} from the jobs: block."""
    out = {}
    for i, line in enumerate(jobs_block):
        m = re.match(r"^  ([A-Za-z0-9_-]+):\s*(#.*)?$", line)
        if not m:
            continue
        body = block(jobs_block, i, 2)
        job = {"if": None, "name": ""}
        for j, sub in enumerate(body):
            k = re.match(r"^    (if|name):\s*(.*)$", sub)
            if not k:
                continue
            value = k.group(2).strip()
            if value in (">-", ">", "|", "|-"):
                value = " ".join(x.strip() for x in block(body, j, 4))
            job[k.group(1)] = value
        out[m.group(1)] = job
    return out


def check_file(path):
    """The refusals for one workflow file, each a line."""
    lines = open(path, encoding="utf-8").read().split("\n")
    rel = os.path.relpath(path, ROOT)
    on_block = top_key(lines, "on")
    types = pull_request_types(on_block or [])
    if types is None or not (set(types) & STARTS_A_HEAD):
        return []
    bad = []
    if types != TYPES:
        bad.append(f"{rel}: pull_request types are {types}, not {TYPES}: marking a draft ready for review would start "
                   "no run")
    found = jobs(top_key(lines, "jobs") or [])
    if not found:
        bad.append(f"{rel}: no jobs read")
    for jid, job in found.items():
        if jid.endswith("-everywhere"):
            if has_draft_rule(job["if"]) or skips_a_draft(job["if"]):
                bad.append(f"{rel}: job {jid} is a verdict and skips a draft: a draft's head would have no verdict")
            if "github.event.pull_request.draft" not in job["name"] or "(not verified: draft)" not in job["name"]:
                bad.append(f"{rel}: job {jid} is a verdict whose name does not give \" (not verified: draft)\" on a "
                           "draft")
        elif not skips_a_draft(job["if"]):
            bad.append(f"{rel}: job {jid} runs on a draft pull request: its if: ({norm(job['if'] or '') or 'none'}) has "
                       f"no top-level && term \"{DRAFT_RULE}\" (or push or dispatch only)")
    return bad


def check(root):
    files = sorted(glob.glob(os.path.join(root, ".github", "workflows", "*.yml")) +
                   glob.glob(os.path.join(root, ".github", "workflows", "*.yaml")))
    if not files:
        print(f"::error::no workflows under {root}/.github/workflows")
        return 1
    bad, scoped = [], 0
    for f in files:
        got = check_file(f)
        bad += got
        on_block = top_key(open(f, encoding="utf-8").read().split("\n"), "on") or []
        types = pull_request_types(on_block)
        scoped += bool(types and set(types) & STARTS_A_HEAD)
    for b in bad:
        print(f"::error title=draft-skip-check::{b}")
    if scoped == 0:
        print("::error title=draft-skip-check::no workflow starts on a pull request: nothing was checked")
        return 1
    if not bad:
        print(f"draft-skip-check: {scoped} workflow(s) that start on a pull request run no leg on a draft and report "
              "\"not verified: draft\"")
    return 1 if bad else 0


def selftest():
    good = sorted(glob.glob(os.path.join(CASES, "good-*.yml")))
    refused = sorted(glob.glob(os.path.join(CASES, "bad-*.yml")))
    rc = 0
    if not good or not refused:
        print(f"::error title=draft-skip-check self-test::read {len(good)} good and {len(refused)} bad cases")
        return 1
    for f in good:
        got = check_file(f)
        if got:
            print(f"::error title=draft-skip-check self-test::{os.path.basename(f)} was refused: {got}")
            rc = 1
        else:
            print(f"draft-skip-check, {os.path.basename(f)}: passes, as planted")
    for f in refused:
        expect = re.search(r"^# expect: (.+)$", open(f, encoding="utf-8").read(), re.M)
        got = check_file(f)
        if not expect:
            print(f"::error title=draft-skip-check self-test::{os.path.basename(f)} has no '# expect:' line")
            rc = 1
        elif not any(expect.group(1).strip() in g for g in got):
            print(f"::error title=draft-skip-check self-test::{os.path.basename(f)} was not refused for "
                  f"{expect.group(1).strip()!r}: {got}")
            rc = 1
        else:
            print(f"draft-skip-check, {os.path.basename(f)}: refused, as planted ({expect.group(1).strip()})")
    print(f"draft-skip-check self-test: {len(good)} good and {len(refused)} bad cases, "
          + ("all as planted" if rc == 0 else "NOT as planted"))
    return rc


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        sys.exit(selftest())
    if len(sys.argv) > 2 or (len(sys.argv) == 2 and sys.argv[1].startswith("-")):
        sys.exit(__doc__)
    sys.exit(check(sys.argv[1] if len(sys.argv) == 2 else ROOT))
