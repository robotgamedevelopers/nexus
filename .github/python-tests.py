#!/usr/bin/env python3
"""Run start directories' Python unittests for one tier, over --jobs worker processes, and fail on anything that is not
a pass.

    python .github/python-tests.py --tier pr|native --start <dir> [--start <dir>]... [--list <file>]... [--jobs N]

The lists name the tests that are not the pr tier's: by default .github/python-mac-tests.txt (a real Mac, every pull
request), .github/python-vendor-tests.txt (a vendor's CLI, the nightly) and .github/python-no-runner-tests.txt
(a harness no CI machine carries: no job runs them). --tier native runs the tests the lists
given name; --tier pr every other test of the start directory, so a test lives in exactly one tier.

The same rules as .github/ctest.sh: a skipped test fails the run, and so does an empty run, an expected failure, an
unexpected success, a module that does not import, and a row in the list that names a test which does not exist.

The picked tests of every start directory are dealt round robin, from one pool, to --jobs worker processes (default
one; server-policy asks for its runner's share of the cores), each its own Python running its share in each start
directory's discovery order. A test class or module with its own setUpClass or setUpModule goes to one worker whole,
so that its set-up runs once. Each worker's output is printed whole when it ends; the run passes only if every worker
ran every test it was dealt and each one passed, and every start directory's tests were all run. A worker that dies
without a result fails the run by name.
"""

import argparse
import json
import os
import subprocess
import sys
import tempfile
import unittest


def flatten(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from flatten(item)
        else:
            yield item


def read_list(path, start):
    rows = set()
    with open(path, encoding="utf-8") as f:
        for number, line in enumerate(f, 1):
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            fields = line.split()
            if len(fields) != 2:
                sys.exit(f"python-tests.py: {path}:{number}: expected '<start directory> <unittest id>', got: {line}")
            if os.path.normpath(fields[0]) == start:
                rows.add(fields[1])
    return rows


def discover(start):
    return list(flatten(unittest.TestLoader().discover(start)))


def unit_key(test):
    """The tests that must share one worker: a class with its own setUpClass, a module with its own setUpModule."""
    cls = type(test)
    module = sys.modules.get(cls.__module__)
    if module is not None and (hasattr(module, "setUpModule") or hasattr(module, "tearDownModule")):
        return ("module", cls.__module__)
    if cls.setUpClass.__func__ is not unittest.TestCase.setUpClass.__func__ or \
            cls.tearDownClass.__func__ is not unittest.TestCase.tearDownClass.__func__:
        return ("class", cls.__module__, cls.__qualname__)
    return ("test", test.id())


def worker(ids_path, result_path):
    """Run the tests ids_path names ('<start directory>\t<unittest id>' a line), each start directory's in its discovery
    order; write the counts, by start directory, to result_path."""
    wanted = {}
    with open(ids_path, encoding="utf-8") as f:
        for line in f:
            if line.strip():
                start, name = line.rstrip("\n").split("\t")
                wanted.setdefault(start, set()).add(name)
    counts = {}
    for start, names in wanted.items():
        tests = [t for t in discover(start) if t.id() in names]
        result = unittest.TextTestRunner(verbosity=2, stream=sys.stdout).run(unittest.TestSuite(tests))
        for test, reason in result.skipped:
            print(f"python-tests.py: SKIPPED {test.id()}: {reason}")
        counts[start] = {
            "dealt": len(names), "found": len(tests), "ran": result.testsRun,
            "failures": len(result.failures), "errors": len(result.errors), "skipped": len(result.skipped),
            "expected_failures": len(result.expectedFailures),
            "unexpected_successes": len(result.unexpectedSuccesses),
        }
    with open(result_path, "w", encoding="utf-8") as f:
        json.dump(counts, f)
    return 0


def deal(plans, jobs):
    """Every start directory's picked tests dealt round robin, unit by unit, to at most jobs shards, one pool for all
    the directories; each shard a list of (start, id)."""
    units = {}
    for start, picked in plans:
        for test in picked:
            units.setdefault((start, unit_key(test)), []).append((start, test.id()))
    shards = [[] for _ in range(min(jobs, len(units)))]
    for number, ids in enumerate(units.values()):
        shards[number % len(shards)].extend(ids)
    return shards


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tier", choices=["pr", "native"], required=True)
    parser.add_argument("--start", action="append", required=True)
    parser.add_argument("--list", action="append")
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--worker", nargs=2, metavar=("IDS", "RESULT"), help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.worker:
        return worker(*args.worker)
    starts = [os.path.normpath(s) for s in args.start]
    if args.jobs < 1:
        sys.exit(f"python-tests.py: --jobs {args.jobs}: at least one worker")

    here = os.path.dirname(os.path.abspath(__file__))
    lists = args.list or [os.path.join(here, name) for name in
                         ("python-mac-tests.txt", "python-vendor-tests.txt", "python-no-runner-tests.txt")]
    plans = []
    for start in starts:
        native = set()
        for path in lists:
            native |= read_list(path, start)
        tests = discover(start)
        ids = {t.id() for t in tests}
        unknown = sorted(native - ids)
        if unknown:
            for name in unknown:
                print(f"python-tests.py: {', '.join(lists)} names {start} {name}, which is not a test there",
                      file=sys.stderr)
            return 1
        picked = [t for t in tests if (t.id() in native) == (args.tier == "native")]
        if not picked:
            print(f"python-tests.py: no {args.tier} tests in {start}", file=sys.stderr)
            return 1
        plans.append((start, picked))

    bad = False
    counts = {start: 0 for start, _ in plans}
    with tempfile.TemporaryDirectory(prefix="python-tests.") as scratch:
        running = []
        for number, shard in enumerate(deal(plans, args.jobs)):
            ids_path = os.path.join(scratch, f"{number}.ids")
            result_path = os.path.join(scratch, f"{number}.json")
            with open(ids_path, "w", encoding="utf-8") as f:
                f.writelines(f"{start}\t{name}\n" for start, name in shard)
            log = open(os.path.join(scratch, f"{number}.log"), "w+", encoding="utf-8")
            process = subprocess.Popen(
                [sys.executable, os.path.abspath(__file__), "--tier", args.tier, "--start", ".",
                 "--worker", ids_path, result_path],
                stdout=log, stderr=subprocess.STDOUT)
            dealt = {}
            for start, _ in shard:
                dealt[start] = dealt.get(start, 0) + 1
            running.append((number, dealt, process, log, result_path))
        for number, dealt, process, log, result_path in running:
            status = process.wait()
            log.seek(0)
            shares = ", ".join(f"{n} of {s}" for s, n in dealt.items())
            print(f"python-tests.py: worker {number}, dealt {shares}:")
            sys.stdout.write(log.read())
            sys.stdout.flush()
            log.close()
            try:
                with open(result_path, encoding="utf-8") as f:
                    results = json.load(f)
            except (OSError, ValueError):
                print(f"python-tests.py: worker {number} ended with status {status} and no result", file=sys.stderr)
                bad = True
                continue
            if status != 0 or set(results) != set(dealt):
                print(f"python-tests.py: worker {number} ended with status {status}, results for {sorted(results)}",
                      file=sys.stderr)
                bad = True
            for start, result in results.items():
                counts[start] = counts.get(start, 0) + result["ran"]
                wrong = sum(result[k] for k in ("failures", "errors", "skipped", "expected_failures",
                                                "unexpected_successes"))
                if wrong or result["ran"] != dealt.get(start) or result["found"] != dealt.get(start):
                    print(f"python-tests.py: worker {number}, {start}: dealt {dealt.get(start)}, "
                          f"found {result['found']}, ran {result['ran']}, {result['failures']} failed, {result['errors']} errors, "
                          f"{result['skipped']} skipped, {result['expected_failures']} expected failures, "
                          f"{result['unexpected_successes']} unexpected successes", file=sys.stderr)
                    bad = True
    for start, picked in plans:
        ran, picked = counts[start], len(picked)
        if ran != picked:
            print(f"python-tests.py: {start} {args.tier}: ran {ran} of {picked}", file=sys.stderr)
            bad = True
    if bad:
        return 1
    for start, _ in plans:
        print(f"python-tests.py: {start} {args.tier}: {counts[start]} passed, none skipped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
