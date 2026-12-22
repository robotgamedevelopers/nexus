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
  - each cargo dep-info file (*.d) under release/ and release/deps/ of every cargo target directory the build's
    commands name (--target-dir, CARGO_TARGET_DIR) and $NEXUS_CARGO_TARGET_DIR: every Rust source of the crates built
    there. A dep-info file written in another checkout of this tree (a crate compiled there and Fresh since) is read
    relative to that checkout. In an area that builds Rust (RUST_AREAS), no tracked file from cargo fails: ninja's list
    names only each crate's manifest, lock file and root source.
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


def rebase_foreign(paths, root, tracked):
    """Files a cargo dep-info file names in another checkout of this repository, read relative to that checkout.

    Cargo keeps a crate's own dep-info relative to its package and writes the absolute *.d file only when it compiles
    the crate. A crate compiled in another checkout into this same target directory (a runner's warm-up from a scratch
    checkout, vision 2026-12-22) and Fresh since keeps that checkout's paths in its *.d file, though what it built from
    are the same files here. A foreign prefix P counts only when every path the dep-info names under P is, after P, a
    tracked file here (so a registry crate's src/lib.rs never stands for this tree's), and P is not / itself.
    Returns (the tracked files, {prefix: count})."""
    foreign = sorted({os.path.normpath(p) for p in paths if os.path.isabs(p)
                      and not os.path.normpath(p).startswith(root + os.sep)})
    candidates = {}
    for p in foreign:
        parts = p.split("/")
        for i in range(2, len(parts)):
            prefix, rest = "/".join(parts[:i]) + "/", "/".join(parts[i:])
            if rest in tracked:
                candidates.setdefault(prefix, []).append(rest)
    valid = {P for P in candidates
             if all(f[len(P):] in tracked for f in foreign if f.startswith(P))}
    out, used = set(), {}
    for p in foreign:
        # The shortest valid prefix: the checkout's root, not a directory inside it.
        for P in sorted((P for P in valid if p.startswith(P)), key=len):
            out.add(p[len(P):])
            used[P] = used.get(P, 0) + 1
            break
    return out, used


def cargo_target_dirs(build, env_dir):
    """The cargo target directories this build's commands name (--target-dir X, CARGO_TARGET_DIR=X), and the job's."""
    dirs = {env_dir} if env_dir else set()
    for word_line in ninja(build, "-t", "commands").splitlines():
        words = word_line.split()
        for i, w in enumerate(words):
            if w == "--target-dir" and i + 1 < len(words):
                dirs.add(words[i + 1])
            elif w.startswith("--target-dir="):
                dirs.add(w.split("=", 1)[1])
            elif w.startswith("CARGO_TARGET_DIR="):
                dirs.add(w.split("=", 1)[1])
    return sorted(d for d in dirs if d)


# The areas whose build compiles a Rust crate: their cargo dep-info must name at least one tracked file, since ninja's
# own list names only each crate's manifest, lock file and root source, and a crate reaching outside itself
# (include_str!, #[path], a path dependency) shows only in cargo's.
RUST_AREAS = {"app-cutover", "app-starlark", "app-ui-kit", "game", "game-fleet", "game-sprint", "game-views"}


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
    targets = cargo_target_dirs(build, os.environ.get("NEXUS_CARGO_TARGET_DIR", ""))
    cargo_paths, dfiles = [], []
    for t in targets:
        dfiles += sorted(glob.glob(os.path.join(t, "release", "*.d")) + glob.glob(os.path.join(t, "release", "deps",
                                                                                             "*.d")))
    for d in dfiles:
        with open(d, errors="replace") as f:
            cargo_paths += parse_cargo_d(f.read())
    here = relative(cargo_paths, build, ROOT, tracked)
    elsewhere, prefixes = rebase_foreign(cargo_paths, ROOT, tracked)
    found["cargo dep-info"] = here | elsewhere
    every = set().union(*found.values())
    print(f"area-inputs {area}: " + ", ".join(f"{n} {len(v)}" for n, v in found.items())
          + f"; {len(every)} tracked files in all")
    print(f"area-inputs {area}: cargo target directories {', '.join(targets) or 'none'}: {len(dfiles)} dep-info files")
    for P, n in sorted(prefixes.items()):
        print(f"area-inputs {area}: {n} cargo dep-info paths were written in another checkout, {P}, and read "
              "relative to it (a crate compiled there and Fresh since)")
    if not every:
        print(f"::error title=area-inputs::{area}: the build in {build} read no tracked file of the checkout, so this "
              "guard checked nothing")
        return 1
    if area in RUST_AREAS and not found["cargo dep-info"]:
        print(f"::error title=area-inputs::{area} builds Rust, but no cargo dep-info file under "
              f"{', '.join(targets) or 'no cargo target directory'} names a tracked file of this repository, so its "
              "crates' sources outside ninja's list (include_str!, #[path], a path dependency) went unchecked")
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
    # A crate compiled in another checkout of this tree and Fresh since: its paths read relative to that checkout; a
    # registry crate's src/lib.rs never stands for this tree's (its other files are not this tree's).
    want("foreign", rebase_foreign(["/scratch/nexus/app/x/src/lib.rs", "/scratch/nexus/app/x/src/a.rs",
                                    "/reg/serde-1/src/lib.rs", "/reg/serde-1/src/de.rs", "/r/app/x/src/lib.rs",
                                    "relative/x.rs"], "/r", {"app/x/src/lib.rs", "app/x/src/a.rs", "src/lib.rs"}),
         ({"app/x/src/lib.rs", "app/x/src/a.rs"}, {"/scratch/nexus/": 2}))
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
