#!/usr/bin/env python3
"""The per-pull-request model jobs' bins: every reversed witness and every trace check (labels model and model_nightly),
and every spec instance measured at SPEC_LIMIT seconds or less, packed into BINS jobs by measured time, so each job's
tests take about the same time and a check that grows moves bins when .github/model-times.txt is refreshed. A test's
number there is the seconds it adds to a 2-core job running ctest -j 2: its time in such a job, halved for a 1-slot
check (a witness or a trace check runs one TLC worker, so two run side by side).

  python3 .github/model-bins.py <build-dir> <bins> <bin>      prints this bin's ctest -R regex of exact names, and on
                                                              its second line `node=true` or `node=false`: whether the
                                                              bin holds a test of the Claude driver's walks (Node)
  python3 .github/model-bins.py --plan <build-dir> <bins>     prints every bin: its tests' measured seconds and count
  python3 .github/model-bins.py --selftest                     the packing against planted cases; exit 1 if any fails

How it packs (the same on every job of a run, so the bins partition the tests by construction): the tests the build
directory's ctest lists under the labels, each with its seconds from the times file; the Claude driver's tests
(NODE_RE: their walks need Node and the driver built, about 7 s a job) go into as few bins as their time allows, the
first ones; then every test, longest first, into the bin with the least time so far (ties: the lowest bin), all in
name order where times are equal. A bin past TARGET seconds is named on stderr as a GitHub warning: raise BINS in
ci.yml. A model test the times file lacks fails every job, naming it: a check is added with its measured time (a test
without one could be a large instance that takes a job past its 2 minutes, or one left out). A bin with no test, a bin
number out of range, and a test listed twice fail too.
"""
import json
import math
import re
import subprocess
import sys

TIMES = ".github/model-times.txt"
DEFAULT = 5.0  # seconds, for a test the times file lacks: about a trace check with its walk at the 90th percentile
TARGET = 45.0  # seconds of tests a bin should stay under on a 2-core share, beside its setup: the job's 1 minute
SPEC_LIMIT = 30.0  # seconds: a spec instance measured longer runs in the nightly alone (witnesses and traces never)
NODE_RE = re.compile(r"^tlc_claude")


def read_times(path):
    """The times file: `<test> <seconds>` a line; `#` comments and blank lines skipped. A malformed line or a test
    listed twice fails."""
    times = {}
    with open(path) as f:
        for n, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            if len(parts) != 2:
                raise SystemExit(f"::error::{path}:{n}: '{line}' is not `<test> <seconds>`")
            name, secs = parts
            try:
                value = float(secs)
            except ValueError:
                raise SystemExit(f"::error::{path}:{n}: '{secs}' is not a number of seconds")
            if value < 0:
                raise SystemExit(f"::error::{path}:{n}: {name} has negative seconds")
            if name in times:
                raise SystemExit(f"::error::{path}:{n}: {name} is listed twice")
            times[name] = value
    return times


def kind(command):
    """A model test's kind from its ctest command (tlc_test's -D definitions): `trace` (the code's walk checked against
    a trace spec, faulty walks included: SEED, FAULTY, FAULT, DATA, or a definition naming a WALK, TRACE or TESTS),
    `witness` (a reversed witness: EXPECT other than pass), `spec` (an instance expected to pass, no walk), or `other`
    (none of these: kept like a witness)."""
    defs = {}
    for a in command:
        m = re.match(r"-D([A-Z_]+)=(.*)$", a)
        if m:
            defs[m.group(1)] = m.group(2)
    if any(k in defs for k in ("SEED", "FAULTY", "FAULT", "DATA")) or any(
            re.search(r"WALK|TRACE|TESTS", k) for k in defs):
        return "trace"
    if "EXPECT" not in defs:
        return "other"
    return "spec" if defs["EXPECT"] == "pass" else "witness"


def model_tests(build):
    """Every model test of the build directory (labels model and model_nightly): {name: kind}."""
    out = subprocess.run(["ctest", "--test-dir", build, "-N", "--show-only=json-v1", "-L", "^model(_nightly)?$"],
                         check=True, capture_output=True, text=True).stdout
    tests = json.loads(out)["tests"]
    names = [t["name"] for t in tests]
    if not names:
        raise SystemExit(f"::error::no model test in {build}: configure it first")
    if len(set(names)) != len(names):
        raise SystemExit("::error::a model test is listed twice by ctest")
    return {t["name"]: kind(t.get("command", [])) for t in tests}


def select(kinds, times):
    """The tests a pull request runs, and the spec instances it leaves to the nightly: every reversed witness and
    every trace check whatever its time, and every spec instance whose measured time is SPEC_LIMIT seconds or less (an
    instance the times file lacks runs, at DEFAULT, though main refuses one first). Both lists by name."""
    pr = sorted(n for n, k in kinds.items() if k != "spec" or times.get(n, DEFAULT) <= SPEC_LIMIT)
    nightly = sorted(n for n, k in kinds.items() if k == "spec" and times.get(n, DEFAULT) > SPEC_LIMIT)
    return pr, nightly


def pack(names, times, bins):
    """Bins as lists of (name, seconds); the warnings for tests without a time. Pure: the selftest drives it."""
    if bins < 1:
        raise SystemExit(f"::error::bins is {bins}, not at least 1")
    missing = sorted(n for n in names if n not in times)
    cost = {n: times.get(n, DEFAULT) for n in names}
    order = lambda n: (-cost[n], n)
    node = sorted((n for n in names if NODE_RE.search(n)), key=order)
    rest = sorted((n for n in names if not NODE_RE.search(n)), key=order)
    out = [[] for _ in range(bins)]
    load = [0.0] * bins
    # The Node tests in the first k bins, k as few as their time allows (each about TARGET); then everything else.
    k = min(bins, max(1, math.ceil(sum(cost[n] for n in node) / TARGET))) if node else 0
    for group, allowed in ((node, range(k)), (rest, range(bins))):
        for n in group:
            b = min(allowed, key=lambda i: (load[i], i))
            out[b].append((n, cost[n]))
            load[b] += cost[n]
    return out, missing


def regex(names):
    return "^(" + "|".join(re.escape(n) for n in sorted(names)) + ")$"


def main(argv):
    if argv[1:2] == ["--selftest"]:
        return selftest()
    plan = argv[1:2] == ["--plan"]
    args = argv[2:] if plan else argv[1:]
    if len(args) != (2 if plan else 3):
        print(__doc__, file=sys.stderr)
        return 2
    build, bins = args[0], int(args[1])
    times = read_times(TIMES)
    kinds = model_tests(build)
    missing = sorted(n for n in kinds if n not in times)
    for n in missing:
        print(f"::error::{n} has no time in {TIMES}: add `{n} <seconds>`, its time in a 2-core job (ctest -R "
              f"'^{n}$' with NEXUS_TLC_CORES=2; half that for a witness or a trace check)", file=sys.stderr)
    if missing:
        return 1
    pr, nightly = select(kinds, times)
    out, _ = pack(pr, times, bins)
    for i, b in enumerate(out, 1):
        secs = sum(c for _, c in b)
        if not b:
            print(f"::error::bin {i} of {bins} has no test: lower BINS in ci.yml", file=sys.stderr)
            return 1
        if secs > TARGET:
            print(f"::warning::bin {i} of {bins} measures {secs:.1f} s of tests, past {TARGET:.0f}: raise BINS in "
                  f"ci.yml", file=sys.stderr)
    if plan:
        for i, b in enumerate(out, 1):
            print(f"bin {i}: {sum(c for _, c in b):6.1f} s, {len(b)} tests, longest {b[0][0]} {b[0][1]:.1f} s")
        total = sum(c for b in out for _, c in b)
        print(f"total {total:.1f} s over {bins} bins, {sum(len(b) for b in out)} tests")
        for n in nightly:
            print(f"nightly alone: {n} {times[n]:.1f} s (a spec instance past {SPEC_LIMIT:.0f} s)")
        return 0
    i = int(args[2])
    if not 1 <= i <= bins:
        print(f"::error::bin {i} is not from 1 to {bins}", file=sys.stderr)
        return 1
    b = out[i - 1]
    print(f"bin {i} of {bins}: {len(b)} tests, {sum(c for _, c in b):.1f} s measured", file=sys.stderr)
    print(regex(n for n, _ in b))
    print("node=" + ("true" if any(NODE_RE.search(n) for n, _ in b) else "false"))
    return 0


def selftest():
    bad = 0

    def check(what, got, want):
        nonlocal bad
        if got == want:
            print(f"model-bins: {what}: as planted")
        else:
            print(f"::error title=model-bins self-test::{what}: got {got!r}, not {want!r}")
            bad = 1

    times = {"a": 30.0, "b": 20.0, "c": 20.0, "d": 10.0, "e": 5.0, "tlc_claude_x": 3.0, "tlc_claude_y": 2.0}
    names = list(times) + ["new_one"]
    out, missing = pack(names, times, 3)
    flat = sorted(n for b in out for n, _ in b)
    check("every test in exactly one bin", flat, sorted(names))
    check("the test without a time is named", missing, ["new_one"])
    check("it costs the default", [c for b in out for n, c in b if n == "new_one"], [DEFAULT])
    check("the Node tests share the first bin", sorted(n for n, _ in out[0] if n.startswith("tlc_claude")),
          ["tlc_claude_x", "tlc_claude_y"])
    check("the longest test leads a bin", [b[0][0] for b in out if b and b[0][0] == "a"], ["a"])
    loads = sorted(round(sum(c for _, c in b), 1) for b in out)
    check("the loads are balanced (longest first, least loaded bin)", loads, [30.0, 30.0, 35.0])
    out2, _ = pack(list(reversed(names)), times, 3)
    check("the packing is the same whatever order ctest lists the tests in", out2, out)
    def cmd(*defs):
        return ["cmake"] + [f"-D{d}" for d in defs] + ["-P", "tlc.cmake"]
    check("a spec instance's kind", kind(cmd("MODULE=M", "CFG=M.cfg", "EXPECT=pass", "WORKERS=4")), "spec")
    check("a reversed witness's kind", kind(cmd("MODULE=W", "EXPECT=invariant", "PROPERTY=P")), "witness")
    check("a trace check's kind", kind(cmd("MODULE=T", "EXPECT=pass", "SEED=1", "STEPS=9", "SIGNWALK=/w")), "trace")
    check("a faulty walk's kind", kind(cmd("MODULE=T", "EXPECT=invariant", "LINKWALK=ON", "FAULTY=tail")), "trace")
    check("a picker trace's kind", kind(cmd("MODULE=T", "EXPECT=pass", "PICKERTRACE=ON")), "trace")
    check("no EXPECT is other", kind(cmd("TLC=x")), "other")
    kinds = {"big_spec": "spec", "small_spec": "spec", "slow_witness": "witness", "slow_trace": "trace",
             "new_spec": "spec", "odd": "other"}
    st = {"big_spec": SPEC_LIMIT + 1, "small_spec": 1.0, "slow_witness": 500.0, "slow_trace": 500.0, "odd": 900.0}
    check("a pull request runs every witness and trace and the specs that fit", select(kinds, st),
          (["new_spec", "odd", "slow_trace", "slow_witness", "small_spec"], ["big_spec"]))
    many = {f"t{i:03d}": 1.0 for i in range(10)}
    out3, _ = pack(list(many), many, 4)
    check("equal times spread by name", [len(b) for b in out3], [3, 3, 2, 2])
    check("a bin's regex matches its names exactly",
          [bool(re.match(regex(["a.b", "c"]), s)) for s in ["a.b", "axb", "c", "cc"]], [True, False, True, False])
    try:
        pack(["a"], times, 0)
        check("zero bins fail", "passed", "failed")
    except SystemExit:
        check("zero bins fail", "failed", "failed")
    import tempfile, os
    for text, what in (("a 1\na 2\n", "a test listed twice fails"), ("a one\n", "a time that is not a number fails"),
                       ("a\n", "a short line fails"), ("a -1\n", "a negative time fails")):
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
            f.write(text)
        try:
            read_times(f.name)
            check(what, "passed", "failed")
        except SystemExit:
            check(what, "failed", "failed")
        finally:
            os.unlink(f.name)
    return bad


if __name__ == "__main__":
    sys.exit(main(sys.argv))
