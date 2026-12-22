#!/usr/bin/env python3
"""Does this pull request change anything an area builds from? The first job of each per-area workflow (app-store.yml's
app-store-everywhere-paths, and so on) runs it, and the area's legs run only when it says run=true.

The paths of each area are in .github/areas.txt, derived from what the area's own build really reads (docs/ci-tiers.md,
"Which areas a pull request starts"). A pull request whose changed files (and, for a rename, the old names) match none
of them does not start the area's legs; its verdict jobs still run and say so ("not run: ..."), so the verdict check is
reported on every pull request (roadmap row 0.3: each verdict a required check).

The changed files: those of the run's merge commit against its first parent (git diff --no-renames, from the paths
job's checkout with fetch-depth 2), or, when the checkout is not that merge commit with its two parents, the pull
request's file list from the API (with the old name of each renamed file).
It fails open: anything but a clean answer runs the area. Not a pull_request event (push, dispatch): run. The file list
unreadable, or the API's at its cap of 3000 files: run. The area missing from areas.txt: run.

  python3 -I .github/area-changed.py AREA            in a workflow: writes run=true|false and why to $GITHUB_OUTPUT
                                                     (env GITHUB_EVENT_NAME, PR_NUMBER, GITHUB_TOKEN, GITHUB_REPOSITORY)
  python3 -I .github/area-changed.py --files AREA F...   the answer for those changed files, printed
  python3 -I .github/area-changed.py --selftest      the planted cases (tests/ci/area-paths/cases.txt) and the lint
  python3 -I .github/area-changed.py --lint          every pattern of areas.txt names at least one tracked file, and
                                                     every area's own workflow file is among its paths
"""
import json
import os
import re
import subprocess
import sys
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
AREAS = os.path.join(HERE, "areas.txt")
CASES = os.path.join(HERE, "..", "tests", "ci", "area-paths", "cases.txt")
API_CAP = 3000  # the pull request files API lists at most this many


class Absent(str):
    """A pattern for a path the build looks for that the tree does not have (cargo's search for a .cargo/config.toml
    above its manifest): adding one changes the build, so it is an area's path, but the lint cannot ask it to name a
    tracked file."""


def areas(text):
    """{area: [patterns]} from areas.txt: `area NAME`, then one pattern a line; `use NAME` takes another area's lines;
    `absent PATTERN` is a path the build looks for that names no tracked file today (Absent)."""
    out, cur = {}, None
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("area "):
            cur = line[5:].strip()
            out.setdefault(cur, [])
        elif cur is None:
            raise ValueError(f"areas.txt: a pattern before any area: {raw!r}")
        elif line.startswith("use "):
            other = line[4:].strip()
            if other not in out:
                raise ValueError(f"areas.txt: area {cur} uses {other}, which is not defined above it")
            out[cur].extend(out[other])
        elif line.startswith("absent "):
            out[cur].append(Absent(line[7:].strip()))
        else:
            out[cur].append(line)
    return out


def match(path, pattern):
    """A path pattern: ** is any run of characters, across directories; * and ? stay within one directory (so
    .github/* names .github's own files and not its workflows)."""
    rx, i = "", 0
    while i < len(pattern):
        if pattern.startswith("**", i):
            rx += ".*"; i += 2
        elif pattern[i] == "*":
            rx += "[^/]*"; i += 1
        elif pattern[i] == "?":
            rx += "[^/]"; i += 1
        else:
            rx += re.escape(pattern[i]); i += 1
    return re.fullmatch(rx, path) is not None


def decide(area, files, table):
    """(run, why) for these changed files."""
    if area not in table:
        return True, f"the area {area} is not in .github/areas.txt, so it runs"
    pats = table[area]
    hit = [f for f in files if any(match(f, p) for p in pats)]
    if hit:
        more = f" and {len(hit) - 3} more" if len(hit) > 3 else ""
        return True, f"{len(hit)} of the {len(files)} changed files are {area}'s: {', '.join(hit[:3])}{more}"
    if not files:
        return True, "the pull request lists no changed file, so it runs"
    return False, (f"none of the {len(files)} changed files is a path {area} builds from (.github/areas.txt): "
                   f"{', '.join(files[:3])}{' ...' if len(files) > 3 else ''}")


def pr_files():
    """The pull request's changed files and, for renames, their old names; None when the list cannot be trusted."""
    api = os.environ.get("GITHUB_API_URL", "https://api.github.com")
    repo, number = os.environ["GITHUB_REPOSITORY"], os.environ["PR_NUMBER"]
    files, page = [], 1
    while True:
        req = urllib.request.Request(f"{api}/repos/{repo}/pulls/{number}/files?per_page=100&page={page}", headers={
            "Authorization": f"Bearer {os.environ['GITHUB_TOKEN']}", "Accept": "application/vnd.github+json"})
        with urllib.request.urlopen(req, timeout=20) as r:
            body = json.load(r)
        for f in body:
            files.append(f["filename"])
            if f.get("previous_filename"):
                files.append(f["previous_filename"])
        if len(body) < 100:
            break
        page += 1
    return files


def merge_files():
    """The files the run's merge commit changes against its first parent (v2's head when GitHub made it): what this
    run builds differs from v2 in exactly these. A rename is a deletion and an addition (--no-renames), so the old name
    counts. Needs the paths job's checkout of the merge commit with fetch-depth 2; None when that is not what is here."""
    head = subprocess.run(["git", "-C", os.path.join(HERE, ".."), "rev-parse", "HEAD"], capture_output=True, text=True)
    sha = os.environ.get("GITHUB_SHA", "")
    if head.returncode != 0 or not sha or head.stdout.strip() != sha:
        return None
    parents = subprocess.run(["git", "-C", os.path.join(HERE, ".."), "rev-list", "--parents", "-n", "1", "HEAD"],
                             capture_output=True, text=True)
    if parents.returncode != 0 or len(parents.stdout.split()) != 3:  # a merge commit: itself and two parents
        return None
    diff = subprocess.run(["git", "-C", os.path.join(HERE, ".."), "diff", "--no-renames", "--name-only", "HEAD^1",
                           "HEAD"], capture_output=True, text=True)
    if diff.returncode != 0:
        return None
    return [f for f in diff.stdout.split("\n") if f]


def in_workflow(area):
    event = os.environ.get("GITHUB_EVENT_NAME", "")
    if event != "pull_request":
        run, why = True, f"a {event or 'non-pull-request'} run runs every area"
    else:
        try:
            files, source = merge_files(), "the merge commit"
            if files is None:  # not the merge commit with its parents: the pull request's file list from the API
                files, source = pr_files(), "the API"
            if source == "the API" and len(files) >= API_CAP:
                run, why = True, f"{len(files)} changed files, at the API's cap: every area runs"
            else:
                run, why = decide(area, files, areas(open(AREAS).read()))
                why += f" (changed files from {source})"
        except Exception as e:  # fail open: an area runs whenever its answer is in doubt
            run, why = True, f"the changed files could not be read ({e}), so it runs"
    print(f"{area}: run={'true' if run else 'false'}: {why}")
    out = os.environ.get("GITHUB_OUTPUT")
    if out:
        with open(out, "a") as f:
            f.write(f"run={'true' if run else 'false'}\nwhy={why.replace(chr(10), ' ')}\n")
    return 0


def lint(table):
    bad = []
    try:
        tracked = subprocess.run(["git", "-C", os.path.join(HERE, ".."), "ls-files"], check=True, capture_output=True,
                                 text=True).stdout.split("\n")
    except Exception as e:
        return [f"cannot list the tracked files ({e})"]
    for area, pats in table.items():
        for p in pats:
            if not isinstance(p, Absent) and not any(match(f, p) for f in tracked if f):
                bad.append(f"{area}: {p} names no tracked file")
        own = f".github/workflows/{area}.yml"
        if own in tracked and not any(match(own, p) for p in pats):
            bad.append(f"{area}: its own workflow {own} is not among its paths")
    # Every workflow that asks for an area (its run: line, python3 -I .github/area-changed.py AREA) names one that is
    # here: a name missing from areas.txt runs the area on every pull request (fail open), which would hide a typo for
    # good.
    for wf in sorted(f for f in tracked if re.fullmatch(r"\.github/workflows/[^/]+\.ya?ml", f)):
        try:
            text = open(os.path.join(HERE, "..", wf)).read()
        except OSError:
            continue
        for asked in re.findall(r"python3 -I \.github/area-changed\.py ([A-Za-z0-9][A-Za-z0-9_-]*)", text):
            if asked not in table:
                bad.append(f"{wf} asks for the area {asked}, which .github/areas.txt does not have")
    return bad


def selftest():
    table = areas(open(AREAS).read())
    bad, n = 0, 0
    for raw in open(CASES):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        area, files, want = (x.strip() for x in line.split("|"))
        n += 1
        run, why = decide(area, [f for f in files.split(",") if f], table)
        if ("run" if run else "skip") != want:
            print(f"::error title=area-changed self-test::{area} with {files}: {'run' if run else 'skip'}, want {want} "
                  f"({why})")
            bad = 1
    print(f"area-changed: {n} planted cases" + (" give what they should" if not bad else ": some failed"))
    if n == 0:
        print(f"::error title=area-changed self-test::no planted case read from {CASES}")
        bad = 1
    problems = lint(table)
    for p in problems:
        print(f"::error title=area-changed lint::{p}")
    if not problems:
        absent = len({p for pats in table.values() for p in pats if isinstance(p, Absent)})
        print(f"area-changed: lint passes ({len(table)} areas; every pattern names a tracked file but the {absent} "
              "absent lines; every workflow asks for an area that is here)")
    # The planted refusals: a typo'd pattern fails the lint, and the same pattern as an absent line does not.
    planted = dict(table, planted=["app/no-such-layer/**"])
    if any("planted: app/no-such-layer/**" in p for p in lint(planted)):
        print("area-changed, planted typo (app/no-such-layer/**): refused, as planted")
    else:
        print("::error title=area-changed self-test::the planted typo passed the lint")
        bad = 1
    if lint(dict(table, planted=[Absent("app/no-such-layer/**")])):
        print("::error title=area-changed self-test::an absent line was refused by the lint")
        bad = 1
    return 1 if bad or problems else 0


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if argv[1:] == ["--lint"]:
        problems = lint(areas(open(AREAS).read()))
        print("\n".join(problems) or "area-changed: lint passes")
        return 1 if problems else 0
    if len(argv) >= 3 and argv[1] == "--files":
        run, why = decide(argv[2], argv[3:], areas(open(AREAS).read()))
        print(f"{argv[2]}: {'run' if run else 'skip'}: {why}")
        return 0
    if len(argv) == 2 and not argv[1].startswith("-"):
        return in_workflow(argv[1])
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
