#!/usr/bin/env python3
"""Run one start directory's Python unittests for one tier, one test at a time on each core, and fail on anything
that is not a pass.

    python .github/python-tests.py --tier pr|native --start <dir> [--list <file>]... [--jobs N]

The lists name the tests that are not the pr tier's: by default .github/python-mac-tests.txt (a real Mac, every pull
request), .github/python-vendor-tests.txt (a vendor's CLI, the nightly) and .github/python-no-runner-tests.txt
(a harness no CI machine carries: no job runs them). --tier native runs the tests the lists
given name; --tier pr every other test of the start directory, so a test lives in exactly one tier.

--jobs is the number of worker processes: by default one per core this process may run on, never more than there are
tests; --jobs 1 runs every test in this process. Each worker is a fresh interpreter (spawn) and takes the next test
when it finishes one, so a slow test holds one core and never the run. A test is isolated in its own process from the
tests running beside it: each makes its own temporary directory and its own sockets, and patches only its own
process's environment. A worker that dies fails the run by name. The slowest tests are listed at the end with their
times, so the next one to grow is seen before it reaches the job's 2-minute limit.

The same rules as .github/ctest.sh: a skipped test fails the run, and so does an empty run, an expected failure, an
unexpected success, a module that does not import, and a row in the list that names a test which does not exist.
"""

import argparse
import concurrent.futures
import multiprocessing
import os
import sys
import time
import unittest

SLOWEST = 10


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


def run_suite(name, suite):
    """Run one test (a suite of it) and return what happened as plain, picklable values."""
    result = unittest.TestResult()
    began = time.monotonic()
    suite.run(result)
    return {
        "id": name,
        "seconds": time.monotonic() - began,
        "run": result.testsRun,
        "failures": [(t.id(), text) for t, text in result.failures],
        "errors": [(t.id(), text) for t, text in result.errors],
        "skipped": [(t.id(), reason) for t, reason in result.skipped],
        "expected_failures": [(t.id(), text) for t, text in result.expectedFailures],
        "unexpected_successes": [(t.id(), "unexpected success") for t in result.unexpectedSuccesses],
    }


def worker_start(start):
    # As discover(start) put it in the parent: the start directory is the top level the test ids are named from.
    sys.path.insert(0, start)


def worker_run(name):
    return run_suite(name, unittest.defaultTestLoader.loadTestsFromName(name))


def cores():
    try:
        return len(os.sched_getaffinity(0))
    except AttributeError:
        return os.cpu_count() or 1


def outcome(r):
    for key, word in (("failures", "FAIL"), ("errors", "ERROR"), ("skipped", "SKIPPED"),
                      ("expected_failures", "EXPECTED FAILURE"), ("unexpected_successes", "UNEXPECTED SUCCESS")):
        if r[key]:
            return word
    return "ok" if r["run"] else "NOT RUN"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tier", choices=["pr", "native"], required=True)
    parser.add_argument("--start", required=True)
    parser.add_argument("--list", action="append")
    parser.add_argument("--jobs", type=int, default=0, help="worker processes; 0 (the default) is one per core")
    args = parser.parse_args()
    start = os.path.normpath(args.start)
    # The tests' fixtures make a home as nexus-server does, owner only, with Path.mkdir(parents=True), which leaves the
    # parents to the umask: under 002 (Ubuntu's default with a group per user, hetzner2's login) they are group-writable,
    # and the driver rightly refuses such an account path ("Unsafe ownership or permissions"): 242 tests failed on that
    # alone. The workers inherit this. The product makes its own folders 0700 whatever the umask (private_dirs), and
    # its tests say so under 002.
    os.umask(0o022)
    if args.jobs < 0:
        sys.exit(f"python-tests.py: --jobs {args.jobs}: expected 0 (one per core) or more")

    here = os.path.dirname(os.path.abspath(__file__))
    lists = args.list or [os.path.join(here, name) for name in
                         ("python-mac-tests.txt", "python-vendor-tests.txt", "python-no-runner-tests.txt")]
    native = set()
    for path in lists:
        native |= read_list(path, start)
    tests = list(flatten(unittest.TestLoader().discover(start)))
    ids = {t.id() for t in tests}
    unknown = sorted(native - ids)
    if unknown:
        for name in unknown:
            print(f"python-tests.py: {', '.join(lists)} names {start} {name}, which is not a test there", file=sys.stderr)
        return 1
    picked = [t for t in tests if (t.id() in native) == (args.tier == "native")]
    if not picked:
        print(f"python-tests.py: no {args.tier} tests in {start}", file=sys.stderr)
        return 1

    # A module that does not import is discovered as unittest's own stand-in test, which only the discovering process
    # can run (its id names no importable test): it runs here, and fails the run as it would serially.
    here_tests = [t for t in picked if type(t).__module__.startswith("unittest.")]
    names = [t.id() for t in picked if not type(t).__module__.startswith("unittest.")]
    jobs = min(args.jobs or cores(), max(len(names), 1))
    if jobs == 1:
        here_tests, names = picked, []

    began = time.monotonic()
    results = []

    def report(r):
        results.append(r)
        print(f"{outcome(r):<7} {r['seconds']:7.2f}s  {r['id']}", flush=True)

    for t in here_tests:
        report(run_suite(t.id(), unittest.TestSuite([t])))
    if names:
        print(f"python-tests.py: {start} {args.tier}: {len(names)} tests on {jobs} workers", flush=True)
        context = multiprocessing.get_context("spawn")
        with concurrent.futures.ProcessPoolExecutor(max_workers=jobs, mp_context=context,
                                                    initializer=worker_start,
                                                    initargs=(os.path.abspath(start),)) as pool:
            futures = {pool.submit(worker_run, name): name for name in names}
            for future in concurrent.futures.as_completed(futures):
                try:
                    report(future.result())
                except Exception as e:  # a worker that died (BrokenProcessPool) or a result that did not come back
                    name = futures[future]
                    report({"id": name, "seconds": 0.0, "run": 0, "failures": [], "skipped": [],
                            "errors": [(name, f"the worker running it did not return a result: {e!r}")],
                            "expected_failures": [], "unexpected_successes": []})
    wall = time.monotonic() - began

    totals = {key: [row for r in results for row in r[key]] for key in
              ("failures", "errors", "skipped", "expected_failures", "unexpected_successes")}
    run = sum(r["run"] for r in results)
    for key in ("failures", "errors", "expected_failures", "unexpected_successes"):
        for name, text in totals[key]:
            print(f"{'=' * 70}\n{key.upper().replace('_', ' ')}: {name}\n{'-' * 70}\n{text}", file=sys.stderr)
    for name, reason in totals["skipped"]:
        print(f"python-tests.py: SKIPPED {name}: {reason}", file=sys.stderr)

    print(f"python-tests.py: {start} {args.tier}: the {min(SLOWEST, len(results))} slowest tests")
    for r in sorted(results, key=lambda r: -r["seconds"])[:SLOWEST]:
        print(f"  {r['seconds']:7.2f}s  {r['id']}")
    print(f"python-tests.py: {start} {args.tier}: {run} tests in {wall:.1f}s on {jobs} "
          f"{'worker' if jobs == 1 else 'workers'} ({sum(r['seconds'] for r in results):.1f}s of test time)")

    bad = sum(len(v) for v in totals.values())
    if run != len(picked) or bad:
        print(f"python-tests.py: {start} {args.tier}: ran {run} of {len(picked)}, "
              f"{len(totals['failures'])} failed, {len(totals['errors'])} errors, {len(totals['skipped'])} skipped, "
              f"{len(totals['expected_failures'])} expected failures, "
              f"{len(totals['unexpected_successes'])} unexpected successes", file=sys.stderr)
        return 1
    print(f"python-tests.py: {start} {args.tier}: {run} passed, none skipped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
