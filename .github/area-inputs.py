#!/usr/bin/env python3
"""Does .github/areas.txt still cover what this area's build really reads? The Linux legs of the areas whose lists were
traced (they check out the whole tree, so no sparse checkout bounds them: app-cutover, app-starlark, app-ui-kit, game,
game-fleet, game-sprint, game-views) run this after their build. It fails, naming each one, for any tracked file of
the checkout the build read that the area's patterns do not cover: such a file would not start the area on a pull
request that changes only it (docs/ci-tiers.md, "Which areas a pull request starts").

What the build read, from the build itself:
  - ninja -t deps: every C and C++ object's depfile (its source and every header it included);
  - ninja -t inputs all: every edge's explicit inputs (custom commands, generators, the cargo builds' listed sources);
  - ninja -t query build.ninja: CMake's own inputs (every CMakeLists.txt and .cmake file the configure read);
  - each cargo dep-info file (*.d) under $NEXUS_CARGO_TARGET_DIR/release: every Rust source of the crates built there.
Only tracked files count (git ls-files): a build-directory file, a system header or a file a past build of a persistent
directory read that the tree no longer has is not a path a pull request can change. A run that finds no tracked input
at all fails too: the guard read nothing, which is never a pass.

Not covered here, and kept in the list by its trace: files a test reads at run time (the Starlark scripts a test loads).

  python3 -I .github/area-inputs.py AREA BUILD_DIR    in a leg, after its build
  python3 -I .github/area-inputs.py --selftest        the planted cases (parsing, and a planted uncovered input)
"""
import glob
import importlib.util
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.realpath(os.path.join(HERE, ".."))


def area_changed():
    spec = importlib.util.spec_from_file_location("area_changed", os.path.join(HERE, "area-changed.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def parse_deps(text):
    """ninja -t deps: a target line, then its dependencies indented, one a line."""
    return [line.strip() for line in text.splitlines() if line[:1] in (" ", "\t") and line.strip()]


def parse_inputs(text):
    """ninja -t inputs all: one path a line."""
    return [line.strip() for line in text.splitlines() if line.strip()]


def parse_query(text):
    """ninja -t query build.ninja: `input: RULE` then the inputs, explicit and after `|` or `||`."""
    out, inputs = [], False
    for line in text.splitlines():
        s = line.strip()
        if s.startswith("input:"):
            inputs = True
            continue
        if s.startswith("outputs:") or s.endswith(":") and not s.startswith("|"):
            inputs = False
            continue
        if inputs and s:
            out.append(s.lstrip("|").strip())
    return [p for p in out if p]


def parse_cargo_d(text):
    """A cargo dep-info file: `output: input input ...` lines (a space in a path is escaped with a backslash)."""
    out = []
    for line in text.splitlines():
        if ":" not in line or line.startswith("#"):
            continue
        _, _, rest = line.partition(": ")
        word = ""
        for tok in rest.split(" "):
            if tok.endswith("\\"):
                word += tok[:-1] + " "
                continue
            word += tok
            if word:
                out.append(word)
            word = ""
    return out


def relative(paths, base, root, tracked):
    """The tracked files of the checkout among these paths (relative ones are the build directory's)."""
    out = set()
    for p in paths:
        full = os.path.realpath(p if os.path.isabs(p) else os.path.join(base, p))
        if full.startswith(root + os.sep):
            rel = full[len(root) + 1:]
            if rel in tracked:
                out.add(rel)
    return out


def uncovered(inputs, patterns, match):
    return sorted(f for f in inputs if not any(match(f, p) for p in patterns))


def ninja(build, *args):
    return subprocess.run(["ninja", "-C", build, *args], check=True, capture_output=True, text=True).stdout


def in_leg(area, build):
    ac = area_changed()
    table = ac.areas(open(os.path.join(HERE, "areas.txt")).read())
    if area not in table:
        print(f"::error title=area-inputs::the area {area} is not in .github/areas.txt")
        return 1
    tracked = set(subprocess.run(["git", "-C", ROOT, "ls-files"], check=True, capture_output=True,
                                 text=True).stdout.split("\n")) - {""}
    build = os.path.realpath(build)
    found = {}
    for name, paths in (("ninja -t deps", parse_deps(ninja(build, "-t", "deps"))),
                        ("ninja -t inputs all", parse_inputs(ninja(build, "-t", "inputs", "all"))),
                        ("CMake's inputs", parse_query(ninja(build, "-t", "query", "build.ninja")))):
        found[name] = relative(paths, build, ROOT, tracked)
    cargo = os.environ.get("NEXUS_CARGO_TARGET_DIR", "")
    cargo_paths = []
    for d in sorted(glob.glob(os.path.join(cargo, "release", "*.d")) + glob.glob(os.path.join(cargo, "release",
                                                                                              "deps", "*.d"))):
        with open(d, errors="replace") as f:
            cargo_paths += parse_cargo_d(f.read())
    found["cargo dep-info"] = relative(cargo_paths, build, ROOT, tracked) if cargo else set()
    every = set().union(*found.values())
    print(f"area-inputs {area}: " + ", ".join(f"{n} {len(v)}" for n, v in found.items())
          + f"; {len(every)} tracked files in all")
    if not every:
        print(f"::error title=area-inputs::{area}: the build in {build} read no tracked file of the checkout, so this "
              "guard checked nothing")
        return 1
    missing = uncovered(every, table[area], ac.match)
    for f in missing:
        how = ", ".join(n for n, v in found.items() if f in v)
        print(f"::error title=area-inputs::{area}'s build reads {f} ({how}), which no pattern of the area in "
              ".github/areas.txt covers: a pull request that changes only it would not start this area; add its "
              "directory to the area")
    if not missing:
        print(f"area-inputs {area}: every tracked file the build read is covered by .github/areas.txt")
    return 1 if missing else 0


def selftest():
    ac = area_changed()
    bad = 0

    def want(what, got, expect):
        nonlocal bad
        if got != expect:
            print(f"::error title=area-inputs self-test::{what}: got {got!r}, want {expect!r}")
            bad = 1

    want("deps", parse_deps("obj/a.o: #deps 3, deps mtime 1 (VALID)\n    ../src/a.cpp\n    /usr/include/stdio.h\n\n"
                            "obj/b.o: #deps 1, deps mtime 1 (VALID)\n    /r/app/x.h\n"),
         ["../src/a.cpp", "/usr/include/stdio.h", "/r/app/x.h"])
    want("inputs", parse_inputs("/r/app/rust/Cargo.toml\n../x.rs\n"), ["/r/app/rust/Cargo.toml", "../x.rs"])
    want("query", parse_query("build.ninja:\n  input: RERUN_CMAKE\n    | /r/CMakeLists.txt\n    | /r/cmake/a.cmake\n"
                              "  outputs:\n    all\n"), ["/r/CMakeLists.txt", "/r/cmake/a.cmake"])
    want("cargo .d", parse_cargo_d("/t/release/liba.rlib: /r/a/src/lib.rs /r/a/src/my\\ file.rs\n\n/r/a/src/lib.rs:\n"),
         ["/r/a/src/lib.rs", "/r/a/src/my file.rs"])
    tracked = {"app/ui_kit/a.cpp", "app/engine/b.h", "cmake/c.cmake"}
    want("relative", relative(["/r/app/ui_kit/a.cpp", "../app/engine/b.h", "/r/build/gen.h", "/usr/include/x.h",
                               "/r/app/new_untracked.h"], "/r/build", "/r", tracked),
         {"app/ui_kit/a.cpp", "app/engine/b.h"})
    # The planted uncovered input: app-ui-kit's list has no app/engine, so a build that reads one of its headers fails.
    table = ac.areas(open(os.path.join(HERE, "areas.txt")).read())
    want("planted uncovered", uncovered({"app/ui_kit/a.cpp", "app/engine/b.h", "cmake/c.cmake"}, table["app-ui-kit"],
                                        ac.match), ["app/engine/b.h"])
    want("covered", uncovered({"app/ui_kit/a.cpp", "cmake/c.cmake"}, table["app-ui-kit"], ac.match), [])
    print("area-inputs: planted cases " + ("give what they should" if not bad else "failed")
          + "; a planted uncovered input (app/engine/b.h in app-ui-kit) is named, as planted")
    return bad


def main(argv):
    if argv[1:] == ["--selftest"]:
        return selftest()
    if len(argv) == 3:
        return in_leg(argv[1], argv[2])
    sys.exit(__doc__)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
