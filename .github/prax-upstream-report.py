#!/usr/bin/env python3
"""Which of nexus's targets build at the Prax main pin (.github/workflows/prax-upstream.yml).

The job configures with NEXUS_PRAX_PIN=main (cmake/prax.cmake), asks CMake's file API for the code model, builds
every nexus target with Ninja keeping going past each failure (-k 0), and then runs this over the build directory and
the build's log. Each nexus target (one whose directory is in nexus's own tree, so not Prax's or another fetched
dependency's; executables and libraries, not utility or interface targets) gets one status:

  built           the whole requested build succeeded and its declared artifacts exist, or on a partial build
                  Ninja has nothing left to do for it (a dry run, `ninja -n <target>`, says "no work to do"; run over a
                  copy of build.ninja, since over build.ninja itself the CONFIGURE_DEPENDS globs make every dry run
                  re-run CMake first and stop there)
  compile failed  one of its own objects failed to compile in this build (a FAILED line names CMakeFiles/<target>.dir)
  link failed     its own sources compiled, and its link or archive failed (a FAILED line names its artifact)
  blocked         nothing of its own failed: something it needs did not build, so Ninja never reached it

The table, with its totals, goes to the job's summary (GITHUB_STEP_SUMMARY when set) and to stdout. It exits 0 when
every target built and 1 otherwise, so the job's check is green only once v2 builds whole at the main pin (the
plan's flip, N8, needs that); the job is not required, so red does not hold a merge.

  prax-upstream-report.py query BUILD_DIR                 writes the file API query (before the configure)
  prax-upstream-report.py report BUILD_DIR LOG CONFIG [RC TARGETS]   the table, optionally with build exit code and target list
  prax-upstream-report.py targets BUILD_DIR               nexus's targets, one per line (what the job builds)
  prax-upstream-report.py --selftest                      the planted cases (no build, no Ninja, no files outside a
                                                          temporary directory)
"""

import json
import os
import re
import subprocess
import sys
import tempfile

KINDS = {"EXECUTABLE", "STATIC_LIBRARY", "SHARED_LIBRARY", "MODULE_LIBRARY", "OBJECT_LIBRARY"}
ORDER = ["compile failed", "link failed", "blocked", "built"]


def write_query(build):
    query = os.path.join(build, ".cmake", "api", "v1", "query")
    os.makedirs(query, exist_ok=True)
    open(os.path.join(query, "codemodel-v2"), "w").close()


def nexus_targets(build):
    """nexus's own targets from the file API's code model: [(name, type, [artifact paths relative to build])]."""
    reply = os.path.join(build, ".cmake", "api", "v1", "reply")
    indexes = sorted(f for f in os.listdir(reply) if f.startswith("index-") and f.endswith(".json"))
    if not indexes:
        raise SystemExit(f"no file API reply in {reply}: was the query written before the configure?")
    with open(os.path.join(reply, indexes[-1])) as f:
        index = json.load(f)
    model = next(o for o in index["objects"] if o["kind"] == "codemodel")
    with open(os.path.join(reply, model["jsonFile"])) as f:
        codemodel = json.load(f)
    config = codemodel["configurations"][0]
    directories = config["directories"]
    out = []
    for entry in config["targets"]:
        source = directories[entry["directoryIndex"]]["source"]
        # A directory in nexus's tree is relative to it; Prax and every other fetched dependency is under the build
        # directory's _deps, an absolute path.
        if os.path.isabs(source):
            continue
        with open(os.path.join(reply, entry["jsonFile"])) as f:
            target = json.load(f)
        if target["type"] not in KINDS:
            continue
        artifacts = [a["path"] for a in target.get("artifacts", [])]
        out.append((target["name"], target["type"], artifacts))
    return sorted(out)


# Ninja 1.12 and later write the edge's exit status first: "FAILED: [code=1] <outputs>".
FAILED = re.compile(r"^FAILED: (?:\[code=-?[0-9]+\] )?(.*)$")
OBJECT_DIR = re.compile(r"(?:^|/)CMakeFiles/([^/]+)\.dir/")


def failures(log_text):
    """From Ninja's output: {target: failed object count}, and the set of failed outputs that are not objects."""
    objects = {}
    others = set()
    for line in log_text.splitlines():
        m = FAILED.match(line.strip())
        if not m:
            continue
        # Ninja names every output of the failed edge, space-separated (a path with a space is escaped as "$ ").
        for output in re.split(r"(?<!\$) ", m.group(1).strip()):
            output = output.replace("$ ", " ")
            o = OBJECT_DIR.search(output)
            if o and re.search(r"\.(o|obj)$", output):
                objects[o.group(1)] = objects.get(o.group(1), 0) + 1
            else:
                others.add(output)
    return objects, others


def classify(targets, objects, others, up_to_date):
    """[(name, type, status, detail)] for each target; up_to_date(name) says whether Ninja has nothing left to do."""
    rows = []
    for name, kind, artifacts in targets:
        if up_to_date(name):
            rows.append((name, kind, "built", ""))
        elif name in objects:
            n = objects[name]
            rows.append((name, kind, "compile failed", f"{n} object{'s' if n != 1 else ''}"))
        elif any(a in others for a in artifacts):
            rows.append((name, kind, "link failed", ""))
        else:
            rows.append((name, kind, "blocked", "a dependency did not build"))
    rows.sort(key=lambda r: (ORDER.index(r[2]), r[0]))
    return rows


def table(rows, config):
    counts = {s: sum(1 for r in rows if r[2] == s) for s in ORDER}
    lines = [
        f"### Prax main pin, {config}: {counts['built']} of {len(rows)} nexus targets build",
        "",
        ", ".join(f"{s}: {counts[s]}" for s in ORDER),
        "",
        "| target | type | status | detail |",
        "|---|---|---|---|",
    ]
    for name, kind, status, detail in rows:
        lines.append(f"| `{name}` | {kind.lower().replace('_', ' ')} | {status} | {detail} |")
    return "\n".join(lines) + "\n"


def ninja_up_to_date(build):
    ninja = None
    with open(os.path.join(build, "CMakeCache.txt")) as f:
        for line in f:
            if line.startswith("CMAKE_MAKE_PROGRAM:"):
                ninja = line.split("=", 1)[1].strip()
    if not ninja:
        raise SystemExit(f"no CMAKE_MAKE_PROGRAM in {build}/CMakeCache.txt")

    # No edge outputs the copy, so Ninja does not regenerate it before the dry run (the status line above says why).
    manifest = os.path.join(build, ".prax-upstream-check.ninja")
    with open(os.path.join(build, "build.ninja"), "rb") as src, open(manifest, "wb") as dst:
        dst.write(src.read())

    def check(name):
        r = subprocess.run([ninja, "-C", build, "-f", os.path.basename(manifest), "-n", name],
                           capture_output=True, text=True)
        return r.returncode == 0 and "no work to do" in r.stdout

    return check


def completed_targets(build, targets, submitted):
    # The nexus-server and nexus-signin-open symlink targets have no OUTPUT. Even immediately after a
    # successful build, ninja -n schedules those commands again for every executable that depends on them.
    # Trust success only for the exact target set submitted to Ninja, and check each declared artifact.
    if not targets or submitted != [name for name, _, _ in targets]:
        raise SystemExit("the submitted Prax build targets do not match the configured targets")
    return {name for name, _, artifacts in targets
            if all(os.path.isfile(os.path.join(build, path)) for path in artifacts)}


def report(build, log, config, rc=None, target_file=None):
    with open(log, errors="replace") as f:
        objects, others = failures(f.read())
    targets = nexus_targets(build)
    if rc == 0:
        with open(target_file) as f:
            complete = completed_targets(build, targets, f.read().splitlines())
        rows = classify(targets, objects, others, complete.__contains__)
    else:
        rows = classify(targets, objects, others, ninja_up_to_date(build))
    text = table(rows, config)
    sys.stdout.write(text)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary:
        with open(summary, "a") as f:
            f.write(text + "\n")
    return 0 if rc in (None, 0) and rows and all(r[2] == "built" for r in rows) else 1


def selftest():
    bad = 0

    def expect(what, got, want):
        nonlocal bad
        if got != want:
            print(f"::error title=prax-upstream-report self-test::{what}: got {got!r}, want {want!r}")
            bad = 1
        else:
            print(f"prax-upstream-report, {what}: as planted")

    log = "\n".join([
        "[1/9] Building CXX object CMakeFiles/nexus_view.dir/src/view.cpp.o",
        "FAILED: CMakeFiles/nexus_view.dir/src/view.cpp.o ",
        "src/view.cpp:1:10: fatal error: 'pr/studio_icon.h' file not found",
        "FAILED: CMakeFiles/nexus_view.dir/src/chat_markdown.cpp.o",
        "FAILED: tests/window/CMakeFiles/test_input.dir/test_input.cpp.o",
        "FAILED: nexus-server ",
        "FAILED: CMakeFiles/odd.dir/a$ b.cpp.o",
        "FAILED: [code=1] CMakeFiles/nexus_frame.dir/src/frame_host.cpp.o ",
        "FAILED: [code=-1] nexus ",
        "ninja: build stopped: cannot make progress due to previous errors.",
    ])
    objects, others = failures(log)
    expect("failed objects by target", objects, {"nexus_view": 2, "test_input": 1, "odd": 1, "nexus_frame": 1})
    expect("failed outputs that are not objects", others, {"nexus-server", "nexus"})

    targets = [
        ("nexus_core", "STATIC_LIBRARY", ["libnexus_core.a"]),
        ("nexus_view", "STATIC_LIBRARY", ["libnexus_view.a"]),
        ("nexus-server", "EXECUTABLE", ["nexus-server"]),
        ("nexus", "EXECUTABLE", ["nexus"]),
        ("test_input", "EXECUTABLE", ["tests/window/test_input"]),
        ("test_view", "EXECUTABLE", ["tests/window/test_view"]),
    ]
    rows = classify(targets, objects, others, lambda n: n == "nexus_core")
    expect("statuses", [(r[0], r[2], r[3]) for r in rows], [
        ("nexus_view", "compile failed", "2 objects"),
        ("test_input", "compile failed", "1 object"),
        ("nexus", "link failed", ""),
        ("nexus-server", "link failed", ""),
        ("test_view", "blocked", "a dependency did not build"),
        ("nexus_core", "built", ""),
    ])
    text = table(rows, "linux-window")
    expect("heading", text.splitlines()[0], "### Prax main pin, linux-window: 1 of 6 nexus targets build")
    expect("totals", text.splitlines()[2], "compile failed: 2, link failed: 2, blocked: 1, built: 1")

    # The code model: a planted file API reply, with one of Prax's targets (an absolute directory, under _deps) and a
    # utility target, both left out.
    with tempfile.TemporaryDirectory() as build:
        write_query(build)
        expect("query written", os.path.exists(os.path.join(build, ".cmake/api/v1/query/codemodel-v2")), True)
        reply = os.path.join(build, ".cmake/api/v1/reply")
        os.makedirs(reply)
        files = {
            "index-2026-12-10T00-00-00-0000.json": {"objects": [{"kind": "codemodel", "jsonFile": "codemodel.json"}]},
            "codemodel.json": {"configurations": [{
                "directories": [{"source": "."}, {"source": "tests/window"}, {"source": build + "/_deps/prax-src"}],
                "targets": [
                    {"name": "nexus", "directoryIndex": 0, "jsonFile": "t-nexus.json"},
                    {"name": "test_input", "directoryIndex": 1, "jsonFile": "t-test.json"},
                    {"name": "pr_app", "directoryIndex": 2, "jsonFile": "t-prax.json"},
                    {"name": "tier_pr_build", "directoryIndex": 0, "jsonFile": "t-util.json"},
                ],
            }]},
            "t-nexus.json": {"name": "nexus", "type": "EXECUTABLE", "artifacts": [{"path": "nexus"}]},
            "t-test.json": {"name": "test_input", "type": "EXECUTABLE",
                            "artifacts": [{"path": "tests/window/test_input"}]},
            "t-prax.json": {"name": "pr_app", "type": "STATIC_LIBRARY", "artifacts": [{"path": "x/libpr_app.a"}]},
            "t-util.json": {"name": "tier_pr_build", "type": "UTILITY"},
        }
        for name, body in files.items():
            with open(os.path.join(reply, name), "w") as f:
                json.dump(body, f)
        expect("nexus's targets from the code model", nexus_targets(build), [
            ("nexus", "EXECUTABLE", ["nexus"]),
            ("test_input", "EXECUTABLE", ["tests/window/test_input"]),
        ])
        # A successful full build needs no dry run, even with always-run dependencies. There is
        # deliberately no Ninja manifest in this fixture. A missing output must still turn it red.
        import contextlib
        import io
        from unittest.mock import patch

        log = os.path.join(build, "build.log")
        submitted = os.path.join(build, "targets")
        os.makedirs(os.path.join(build, "tests/window"))
        for name in ("build.log", "nexus", "tests/window/test_input"):
            open(os.path.join(build, name), "w").close()
        with open(submitted, "w") as f:
            f.write("nexus\ntest_input\n")
        with patch.dict(os.environ, GITHUB_STEP_SUMMARY=""):
            with contextlib.redirect_stdout(io.StringIO()):
                success = report(build, log, "selftest", 0, submitted)
                os.remove(os.path.join(build, "nexus"))
                missing = report(build, log, "selftest", 0, submitted)
        expect("successful full build without a dry run", success, 0)
        expect("missing artifact", missing, 1)
        try:
            completed_targets(build, nexus_targets(build), ["test_input"])
        except SystemExit:
            pass
        else:
            expect("partial target list rejected", False, True)
    return bad


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) == 3 and argv[1] == "query":
        write_query(argv[2])
        return 0
    if len(argv) == 3 and argv[1] == "targets":
        for name, _, _ in nexus_targets(argv[2]):
            print(name)
        return 0
    if len(argv) == 7 and argv[1] == "report":
        return report(argv[2], argv[3], argv[4], int(argv[5]), argv[6])
    if len(argv) == 5 and argv[1] == "report":
        return report(argv[2], argv[3], argv[4])
    sys.stderr.write(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
