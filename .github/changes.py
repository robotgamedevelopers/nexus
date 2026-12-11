#!/usr/bin/env python3
"""The change-detect gate of v2's per-commit CI: which layers a change touches, and so which workflows build.

Every v2 workflow (core.yml, app*.yml, game*.yml, v2-unified.yml, v2-macos.yml) opens with a `changes` job, on Linux,
about 10 s, that runs `changes.py gate WORKFLOW`. Its legs run only when the change touches a layer the workflow builds,
or one those layers build on (WORKFLOWS below); otherwise they are skipped, and the workflow's -everywhere check passes
with each such leg named "not needed" (.github/everywhere.py, UNCHANGED). A pull request's change is its diff against
its base (the API's list of its files); a push's is the push's own (before...after). A change to .github/** is
everything, and so is any change whose files cannot be read in full: an event without a diff (workflow_dispatch), a
new branch, a forced push, the API down, or past the API's limit (3000 files of a pull request, 300 of a compare).

Layers, by the first rule that matches a path:
  ci             .github/**: everything runs
  core           core/**
  app/<x>        app/<x>/** for each of SUBLAYERS (app/common is one: headers that several share)
  app            the rest of app/** (A1: runtime, broker, application, engine, tests, cmake, models)
  game/<x>       game/fleet, game/sprint, game/views
  game           the rest of game/** (prelude, runner, policy, tools, the S2+S4 Starlark)
  v2-root        the top-level CMakeLists.txt, cmake/**, tests/v2_* (the unified build's own)
  schema         schema/** (the cutover's wire schema)
  drivers        drivers/**          (v1; no v2 workflow builds it)
  tools          tools/**            (the Go tools; their own CI, not v2's)
  docs           docs/**, and any *.md, LICENSE or AGENTS.md outside the layers above
  v1             anything else (src/, tests/, macos/, linux/, watch/, models/, policy/: ci.yml's, on main)
A docs-only change runs no v2 build at all. A file inside a layer is that layer's whatever its kind: a README in
app/bus is app/bus's, since a test may read it.

Usage:
  changes.py gate WORKFLOW        in a workflow's `changes` job: writes run, layers, reason, macos-layers and cutover to
                                  GITHUB_OUTPUT, and a line to the step summary. reason is why a leg of WORKFLOW the gate
                                  skips is not needed: empty when it skips none (v2-macos: the cutover leg)
  changes.py layers PATH...       the layers of these paths, one per line (for a person)
  changes.py tests LAYERS BUILD   reads `ctest --show-only=json-v1` of BUILD on stdin, prints the ctest -R regex of the
                                  tests that LAYERS (space separated, or "all") need run (v2-macos.yml)
  changes.py check ROOT           every per-commit v2 workflow under ROOT/.github/workflows has the gate, by its own
                                  name, and WORKFLOWS names no workflow that is not there
The self-test is .github/changes_test.py (no network).
"""
import fnmatch
import json
import os
import re
import sys
import urllib.request

SUBLAYERS = ("bus", "common", "cutover", "drivers", "edges", "jobs", "migration", "starlark", "store", "sync", "ui_kit",
             "users", "vault", "wall", "window")
GAME_SUBLAYERS = ("fleet", "sprint", "views")
V2_LAYERS = frozenset(["core", "app", "game", "v2-root", "schema"] + [f"app/{x}" for x in SUBLAYERS] +
                      [f"game/{x}" for x in GAME_SUBLAYERS])
EVERYTHING = "ci"

# Each workflow: the layers whose change makes it run. The sparse checkouts of the workflows that have one are the
# dependency closure their builds are proven to need (a build sees no other file); the others are read from their
# CMakeLists (app/cutover pulls in core, schema/gen and most of app; app/starlark and app/ui_kit read game/prelude).
_ALL_APP = frozenset(["app"] + [f"app/{x}" for x in SUBLAYERS])
WORKFLOWS = {
    "core": {"core"},
    "app": {"core", "app", "app/common"},
    "app-bus": {"app/bus", "app/common"},
    "app-cutover": {"core", "schema", "game"} | _ALL_APP,
    "app-drivers": {"app/store", "app/common", "app/drivers"},
    "app-edges": {"core", "app/vault", "app/jobs", "app/common", "app/edges"},
    "app-migration": {"core", "app/store", "app/common", "app/vault", "app/bus", "app/migration"},
    "app-security": {"app/wall", "app/users"},
    "app-starlark": {"app/starlark", "app/common", "game"},
    "app-store": {"app/store"},
    "app-sync": {"app/store", "app/sync"},
    "app-ui-kit": {"app/ui_kit", "app/starlark", "app/common", "game"},
    "app-vault": {"app/common", "app/vault"},
    "app-window": {"app/common", "app/store", "app/sync", "app/window"},
    "game": {"game"},
    "game-fleet": {"game", "game/fleet"},
    "game-sprint": {"game", "game/sprint"},
    "game-views": {"game", "game/sprint", "game/views"},
    "v2-unified": set(V2_LAYERS),
    "v2-macos": set(V2_LAYERS),
}

# v2-macos.yml builds the whole unified tree once and runs the tests of what the change touches. A test's layer is
# where it was registered (its WORKING_DIRECTORY in the build tree, which ctest sets to the registering directory unless
# the test names another); each test layer runs when any layer it needs changed. "engine" is what app/CMakeLists.txt
# registers in the unified build (app/ itself, app/run, app/application): nexus-engine and Nexus.app, over every layer.
TEST_LAYERS = {
    "core": {"core"},
    "app": WORKFLOWS["app"],
    "engine": set(V2_LAYERS),
    "root": set(V2_LAYERS),
    "game": {"game"},
    "game/fleet": WORKFLOWS["game-fleet"],
    "game/sprint": WORKFLOWS["game-sprint"],
    "game/views": WORKFLOWS["game-views"],
}
for _x, _wf in (("bus", "app-bus"), ("drivers", "app-drivers"), ("migration", "app-migration"),
                ("starlark", "app-starlark"), ("store", "app-store"), ("sync", "app-sync"), ("ui_kit", "app-ui-kit"),
                ("vault", "app-vault"), ("window", "app-window"), ("wall", "app-security"), ("users", "app-security")):
    TEST_LAYERS[f"app/{_x}"] = WORKFLOWS[_wf]
TEST_LAYERS["app/jobs"] = {"core", "app/vault", "app/jobs", "app/common"}
TEST_LAYERS["app/edges"] = WORKFLOWS["app-edges"]
# The build-tree directories of each test layer (first match, longest first); a test anywhere else is "engine".
TEST_DIRS = sorted([("core", "core"), ("app/tests", "app"), ("game", "game")] +
                   [(f"app/{x}", f"app/{x}") for x in SUBLAYERS if x not in ("common", "cutover")] +
                   [(f"game/{x}", f"game/{x}") for x in GAME_SUBLAYERS], key=lambda p: -len(p[0]))


def layer_of(path):
    """The layer of one repository path."""
    p = path[2:] if path.startswith("./") else path
    head, _, rest = p.partition("/")
    if head == ".github":
        return EVERYTHING
    if head == "core":
        return "core"
    if head == "app":
        sub = rest.partition("/")[0]
        return f"app/{sub}" if sub in SUBLAYERS and "/" in rest else "app"
    if head == "game":
        sub = rest.partition("/")[0]
        return f"game/{sub}" if sub in GAME_SUBLAYERS and "/" in rest else "game"
    if p == "CMakeLists.txt" or head == "cmake" or p.startswith("tests/v2_"):
        return "v2-root"
    if head in ("schema", "drivers", "tools", "docs"):
        return head
    if p.endswith(".md") or p in ("LICENSE", "AGENTS.md"):
        return "docs"
    return "v1"


def layers_of(paths):
    return {layer_of(p) for p in paths}


def runs(workflow, layers):
    """Whether WORKFLOW runs for a change touching LAYERS (None: everything)."""
    if layers is None or EVERYTHING in layers:
        return True
    return bool(WORKFLOWS[workflow] & layers)


def test_layers(layers):
    """The test layers a change touching LAYERS runs (None: everything)."""
    if layers is None or EVERYTHING in layers:
        return set(TEST_LAYERS)
    return {t for t, needs in TEST_LAYERS.items() if needs & layers}


def describe(layers):
    if layers is None:
        return "everything"
    return " ".join(sorted(layers)) or "nothing"


# --- reading the change ---------------------------------------------------------------------------------------------

def _get(url, token):
    req = urllib.request.Request(url, headers={"Accept": "application/vnd.github+json",
                                               **({"Authorization": f"Bearer {token}"} if token else {})})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)


def changed_files(event_name, event, api, repo, token, get=_get):
    """The change's files, or (None, why) when it is to be read as everything."""
    if event_name == "pull_request":
        pr = event.get("pull_request") or {}
        n, total = pr.get("number"), pr.get("changed_files")
        if not n:
            return None, "the event names no pull request"
        files, page = [], 1
        while True:
            body = get(f"{api}/repos/{repo}/pulls/{n}/files?per_page=100&page={page}", token)
            files += [f["filename"] for f in body] + [f["previous_filename"] for f in body if f.get("previous_filename")]
            if len(body) < 100:
                break
            page += 1
            if page > 30:
                return None, "past the 3000 files the API lists"
        if isinstance(total, int) and len({f for f in files}) < total:
            return None, f"the API listed fewer files than the pull request's {total}"
        return files, f"pull request #{n}"
    if event_name == "push":
        before, after = event.get("before") or "", event.get("after") or ""
        if not before or set(before) == {"0"} or event.get("forced"):
            return None, "a new branch or a forced push"
        body = get(f"{api}/repos/{repo}/compare/{before}...{after}", token)
        listed = body.get("files") or []
        if len(listed) >= 300:
            return None, "past the 300 files a compare lists"
        if body.get("status") not in ("ahead", "identical"):
            return None, f"the push is {body.get('status')} of its parent"
        files = [f["filename"] for f in listed] + [f["previous_filename"] for f in listed if f.get("previous_filename")]
        return files, f"push {before[:9]}...{after[:9]}"
    return None, f"a {event_name or 'manual'} run"


def write_output(values):
    path = os.environ.get("GITHUB_OUTPUT")
    if path:
        with open(path, "a") as f:
            for k, v in values.items():
                f.write(f"{k}={v}\n")


def gate(workflow, get=_get):
    if workflow not in WORKFLOWS:
        print(f"::error title=changes::no workflow {workflow!r} in .github/changes.py WORKFLOWS")
        return 1
    event_name = os.environ.get("GITHUB_EVENT_NAME", "")
    try:
        with open(os.environ["GITHUB_EVENT_PATH"]) as f:
            event = json.load(f)
    except (KeyError, OSError, ValueError):
        event = {}
    try:
        files, source = changed_files(event_name, event, os.environ.get("GITHUB_API_URL", "https://api.github.com"),
                                      os.environ.get("GITHUB_REPOSITORY", ""), os.environ.get("GITHUB_TOKEN", ""), get)
    except Exception as e:  # never skip on a diff we could not read
        print(f"::warning title=changes::could not read the change ({e}); everything runs")
        files, source = None, "the change could not be read"
    layers = None if files is None else layers_of(files)
    run = runs(workflow, layers)
    needs = sorted(WORKFLOWS[workflow])
    if layers is None:
        why = f"everything runs: {source}"
    elif EVERYTHING in layers:
        why = f"everything runs: {source} changes .github"
    elif run:
        why = f"{source} touches {describe(layers & WORKFLOWS[workflow])}"
    else:
        why = f"{source} touches {describe(layers)}, none of {' '.join(needs)}"
    tests = test_layers(layers)
    cutover = runs("app-cutover", layers)
    values = {
        "run": "true" if run else "false",
        "layers": describe(layers),
        "macos-layers": "all" if tests == set(TEST_LAYERS) else " ".join(sorted(tests)),
        "cutover": "true" if cutover else "false",
        # everywhere.py names each skipped leg "not needed (<reason>)"
        "reason": "" if run else f"nothing of {' '.join(needs)} changed",
    }
    if workflow == "v2-macos" and run and not cutover:
        # Its one leg the gate may skip while the workflow runs: the cutover's.
        values["reason"] = f"nothing of {' '.join(sorted(WORKFLOWS['app-cutover']))} changed"
    write_output(values)
    line = f"{workflow}: {'runs' if run else 'skipped'}; {why}"
    print(line)
    for k, v in values.items():
        print(f"  {k}: {v}")
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(f"### {workflow}: change-detect gate\n\n{line}\n\nlayers changed: {describe(layers)}\n")
    return 0


# --- v2-macos: the tests to run -------------------------------------------------------------------------------------

def test_layer_of(rel):
    """The test layer of a test registered at build-tree directory REL (relative, '' for the top)."""
    if rel in ("", "."):
        return "root"
    for prefix, layer in TEST_DIRS:
        if rel == prefix or rel.startswith(prefix + "/"):
            return layer
    return "engine"


def select_tests(ctest_json, build, wanted):
    """The names of the tests in ctest's json-v1 whose test layer is in WANTED (a set, or None for all)."""
    build = os.path.realpath(build)
    names = []
    for t in ctest_json.get("tests", []):
        props = {p["name"]: p["value"] for p in t.get("properties", [])}
        wd = os.path.realpath(props.get("WORKING_DIRECTORY", build))
        rel = os.path.relpath(wd, build) if (wd == build or wd.startswith(build + os.sep)) else "?"
        if wanted is None or test_layer_of("" if rel == "." else rel) in wanted:
            names.append(t["name"])
    return names


def tests_regex(names):
    return "^(" + "|".join(re.escape(n) for n in sorted(names)) + ")$" if names else ""


# --- check: every per-commit v2 workflow has the gate ---------------------------------------------------------------

def check(root):
    d = os.path.join(root, ".github", "workflows")
    bad = []
    for wf in sorted(WORKFLOWS):
        f = os.path.join(d, f"{wf}.yml")
        if not os.path.exists(f):
            bad.append(f"WORKFLOWS names {wf}, but there is no .github/workflows/{wf}.yml")
            continue
        text = open(f).read()
        if f"python3 -I .github/changes.py gate {wf}\n" not in text:
            bad.append(f".github/workflows/{wf}.yml has no `python3 -I .github/changes.py gate {wf}` step")
        if "ready_for_review" not in text:
            bad.append(f".github/workflows/{wf}.yml: its pull_request trigger lacks ready_for_review, so a draft made "
                       "ready would run nothing")
        if "-everywhere-legs:" in text and "UNCHANGED: ${{ needs.changes.outputs.reason }}" not in text:
            bad.append(f".github/workflows/{wf}.yml: its -everywhere-legs job does not pass the gate's reason "
                       "(UNCHANGED), so a skipped layer would read as not verified")
    # A v2 workflow that runs per pull request and is not in WORKFLOWS escapes the gate.
    for name in sorted(os.listdir(d)):
        if not name.endswith(".yml") or name[:-4] in WORKFLOWS:
            continue
        if fnmatch.fnmatch(name, "app*.yml") or fnmatch.fnmatch(name, "game*.yml") or name.startswith("v2-") \
                or name == "core.yml":
            if name == "v2-lint.yml":
                continue
            bad.append(f".github/workflows/{name} looks like a per-commit v2 workflow but .github/changes.py "
                       "WORKFLOWS does not name it")
    for b in bad:
        print(f"::error title=changes check::{b}")
    if not bad:
        print(f"changes check: all {len(WORKFLOWS)} v2 workflows have the gate")
    return 1 if bad else 0


def main(argv):
    if len(argv) >= 3 and argv[1] == "gate":
        return gate(argv[2])
    if len(argv) >= 2 and argv[1] == "layers":
        for p in argv[2:]:
            print(f"{layer_of(p)}\t{p}")
        return 0
    if len(argv) == 4 and argv[1] == "tests":
        wanted = None if argv[2].strip() in ("all", "") else set(argv[2].split())
        names = select_tests(json.load(sys.stdin), argv[3], wanted)
        print(tests_regex(names))
        print(f"changes.py tests: {len(names)} tests for {argv[2]}", file=sys.stderr)
        return 0
    if len(argv) == 3 and argv[1] == "check":
        return check(argv[2])
    print(__doc__.split("Usage:")[1].split("The self-test")[0], file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
